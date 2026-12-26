#include "LocalZPlanner.hpp"
#include "LocalZHeight.hpp"
#include "LocalZMaskPreparation.hpp"
#include "LocalZPassOrder.hpp"
#include "../MixedFilament/Slicing.hpp"
#include "../MixedFilament/ChannelMap.hpp"
#include "../Slicing/LayerGeometryBatch.hpp"
#include "../Print.hpp"
#include "../Slicing.hpp"
#include "../Layer.hpp"
#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../I18N.hpp"
#include <boost/log/trivial.hpp>
#include <tbb/parallel_for.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <map>

#define L(s) Slic3r::I18N::translate(s)
namespace Slic3r {
using namespace MixedFilamentSlicing;

static bool fit_pass_heights_to_interval(std::vector<double>& passes, double base_height, double lo, double hi)
{
    if (passes.empty() || base_height <= EPSILON)
        return false;

    double sum   = std::accumulate(passes.begin(), passes.end(), 0.0);
    double delta = base_height - sum;

    auto within = [lo, hi](double h) { return h >= lo - EPSILON && h <= hi + EPSILON; };
    if (std::abs(delta) > EPSILON) {
        if (within(passes.back() + delta)) {
            passes.back() += delta;
            delta = 0.0;
        } else if (delta > 0.0) {
            for (size_t i = passes.size(); i > 0 && delta > EPSILON; --i) {
                double&      h    = passes[i - 1];
                const double room = hi - h;
                if (room <= EPSILON)
                    continue;
                const double take = std::min(room, delta);
                h += take;
                delta -= take;
            }
        } else {
            for (size_t i = passes.size(); i > 0 && delta < -EPSILON; --i) {
                double&      h    = passes[i - 1];
                const double room = h - lo;
                if (room <= EPSILON)
                    continue;
                const double take = std::min(room, -delta);
                h -= take;
                delta += take;
            }
        }
    }

    if (std::abs(delta) > 1e-6)
        return false;
    return std::all_of(passes.begin(), passes.end(), within);
}

static bool sanitize_local_z_pass_heights(std::vector<double>& passes, double base_height, double min_sublayer_height)
{
    if (passes.empty() || base_height <= EPSILON)
        return false;

    const double lo = std::max<double>(0.01, min_sublayer_height);
    const double hi = std::max<double>(lo, base_height);
    for (double& h : passes) {
        if (!std::isfinite(h))
            h = lo;
        h = std::clamp(h, lo, hi);
    }
    return fit_pass_heights_to_interval(passes, base_height, lo, hi);
}

static std::vector<double> build_uniform_local_z_pass_heights(double base_height, double min_sublayer_height, size_t max_passes_limit = 0)
{
    std::vector<double> out;
    if (base_height <= EPSILON)
        return out;

    const double lo         = std::max<double>(0.01, min_sublayer_height);
    const double hi         = std::max<double>(lo, base_height);
    size_t       min_passes = size_t(std::max<double>(1.0, std::ceil((base_height - EPSILON) / hi)));
    size_t       max_passes = size_t(std::max<double>(1.0, std::floor((base_height + EPSILON) / lo)));
    size_t       pass_count = min_passes;

    if (max_passes >= min_passes) {
        const double target_step   = 0.5 * (lo + hi);
        const size_t target_passes = size_t(std::max<double>(1.0, std::llround(base_height / std::max<double>(target_step, EPSILON))));
        pass_count                 = std::clamp(target_passes, min_passes, max_passes);
    }

    if (max_passes_limit > 0) {
        const size_t capped_limit = std::max<size_t>(1, max_passes_limit);
        if (pass_count > capped_limit)
            pass_count = capped_limit;
    }

    if (pass_count == 1 && base_height >= 2.0 * lo - EPSILON && max_passes >= 2)
        pass_count = 2;

    if (pass_count <= 1) {
        out.emplace_back(base_height);
        return out;
    }

    const double uniform_height = base_height / double(pass_count);
    out.assign(pass_count, uniform_height);

    // Keep the accumulated numeric error at the very top of the interval.
    double accumulated = 0.0;
    for (size_t i = 0; i + 1 < out.size(); ++i)
        accumulated += out[i];
    out.back() = std::max<double>(EPSILON, base_height - accumulated);
    return out;
}

static std::vector<double> build_uniform_local_z_pass_heights_exact(double base_height, double min_sublayer_height, size_t pass_count)
{
    if (base_height <= EPSILON || pass_count == 0)
        return {};

    const double lo = std::max<double>(0.01, min_sublayer_height);
    const double hi = std::max<double>(lo, base_height);
    if (pass_count == 1)
        return {base_height};

    if (double(pass_count) * lo > base_height + EPSILON || double(pass_count) * hi < base_height - EPSILON)
        return {};

    std::vector<double> out(pass_count, base_height / double(pass_count));
    if (!fit_pass_heights_to_interval(out, base_height, lo, hi))
        return {};
    return out;
}

static inline void compute_local_z_component_heights(
    int mix_b_percent, double base_height, double min_sublayer_height, double& h_a, double& h_b)
{
    const auto heights = mixed_filament_local_z_pair_heights(base_height, min_sublayer_height, mix_b_percent);
    h_a                = heights.first;
    h_b                = heights.second;
}

static bool choose_local_z_start_with_component_a(const std::vector<double>& pass_heights,
                                                  double                     expected_h_a,
                                                  double                     expected_h_b,
                                                  size_t                     cadence_index)
{
    // Match component fractions, since fitting to the nominal layer can change
    // the absolute pass heights. Absolute errors can tie and swap unequal components.
    double even_height  = 0.0;
    double total_height = 0.0;
    for (size_t pass_i = 0; pass_i < pass_heights.size(); ++pass_i) {
        total_height += pass_heights[pass_i];
        if ((pass_i % 2) == 0)
            even_height += pass_heights[pass_i];
    }
    const double ratio_a    = expected_h_a / std::max<double>(EPSILON, expected_h_a + expected_h_b);
    const double ratio_even = even_height / std::max<double>(EPSILON, total_height);
    const double err_ab     = std::abs(ratio_even - ratio_a);
    const double err_ba     = std::abs((1.0 - ratio_even) - ratio_a);

    if (err_ab + 1e-6 < err_ba)
        return true;
    if (err_ba + 1e-6 < err_ab)
        return false;

    // When the requested component heights are equal (for example 50/50),
    // either A/B or B/A is numerically identical. Preserve the existing
    // row cadence so equal-split layers keep the normal local-Z A/B/A/B
    // sequence instead of flipping AB|BA between nominal layers.
    if (std::abs(expected_h_a - expected_h_b) <= 1e-6) {
        return (cadence_index % 2) == 0;
    }

    return expected_h_a >= expected_h_b;
}

static std::vector<double> build_local_z_alternating_pass_heights(
    double base_height, double min_sublayer_height, double gradient_h_a, double gradient_h_b, size_t max_passes_limit = 0)
{
    if (base_height <= EPSILON)
        return {};

    const double minimum = std::max<double>(0.01, min_sublayer_height);
    if (gradient_h_a <= EPSILON || gradient_h_b <= EPSILON || base_height < 2.0 * minimum - EPSILON ||
        (max_passes_limit > 0 && max_passes_limit < 2))
        return {base_height};

    const double cycle_h  = std::max<double>(EPSILON, gradient_h_a + gradient_h_b);
    const double ratio_a  = std::clamp(gradient_h_a / cycle_h, 0.0, 1.0);
    const double height_a = std::clamp(base_height * ratio_a, minimum, base_height - minimum);
    return {height_a, base_height - height_a};
}

static std::vector<double> build_local_z_two_pass_heights(double base_height,
                                                          double min_sublayer_height,
                                                          double gradient_h_a,
                                                          double gradient_h_b)
{
    if (base_height <= EPSILON)
        return {};

    const double lo = std::max<double>(0.01, min_sublayer_height);
    const double hi = std::max<double>(lo, base_height);
    if (gradient_h_a <= EPSILON || gradient_h_b <= EPSILON || base_height < 2.0 * lo - EPSILON)
        return {base_height};

    const double cycle_h = std::max<double>(EPSILON, gradient_h_a + gradient_h_b);
    const double ratio_a = std::clamp(gradient_h_a / cycle_h, 0.0, 1.0);

    const double h_a_min = std::max(lo, base_height - hi);
    const double h_a_max = std::min(hi, base_height - lo);
    if (h_a_min > h_a_max + EPSILON)
        return {base_height};

    const double h_a = std::clamp(base_height * ratio_a, h_a_min, h_a_max);
    const double h_b = base_height - h_a;

    std::vector<double> out{h_a, h_b};
    if (!fit_pass_heights_to_interval(out, base_height, lo, hi))
        return {base_height};
    return out;
}

static std::vector<double> build_local_z_pass_heights(
    double base_height, double min_sublayer_height, double preferred_a, double preferred_b, size_t max_passes_limit = 0)
{
    if (base_height <= EPSILON)
        return {};

    const double lo = std::max<double>(0.01, min_sublayer_height);
    const double hi = std::max<double>(lo, base_height);

    std::vector<double> cadence_unit;
    if (preferred_a > EPSILON)
        cadence_unit.push_back(std::clamp(preferred_a, lo, hi));
    if (preferred_b > EPSILON)
        cadence_unit.push_back(std::clamp(preferred_b, lo, hi));

    if (!cadence_unit.empty()) {
        std::vector<double> out;
        out.reserve(size_t(std::ceil(base_height / lo)) + 2);

        double z_used = 0.0;
        size_t idx    = 0;
        size_t guard  = 0;
        while (z_used + cadence_unit[idx] < base_height - EPSILON && guard++ < 100000) {
            out.push_back(cadence_unit[idx]);
            z_used += cadence_unit[idx];
            idx = (idx + 1) % cadence_unit.size();
        }

        const double remainder = base_height - z_used;
        if (remainder > EPSILON)
            out.push_back(remainder);

        if (fit_pass_heights_to_interval(out, base_height, lo, hi) && (max_passes_limit == 0 || out.size() <= max_passes_limit))
            return out;

        if (max_passes_limit > 0 && preferred_a > EPSILON && preferred_b > EPSILON)
            return build_local_z_alternating_pass_heights(base_height, min_sublayer_height, preferred_a, preferred_b, max_passes_limit);
    }

    return build_uniform_local_z_pass_heights(base_height, lo, max_passes_limit);
}

static std::vector<unsigned int> decode_blend_component_ids(const MixedFilament& mf, size_t num_physical)
{
    auto ids = decode_gradient_component_ids(mf, num_physical);
    if (ids.empty()) {
        if (mf.component_a > 0 && mf.component_a <= num_physical)
            ids.push_back(mf.component_a);
        if (mf.component_b > 0 && mf.component_b <= num_physical && mf.component_b != mf.component_a)
            ids.push_back(mf.component_b);
    }
    return ids;
}

static std::vector<int> decode_blend_component_weights(const MixedFilament& mf, size_t num_physical, size_t count)
{
    auto weights = decode_gradient_component_weights(mf, count);
    if (weights.empty() && count == 2)
        weights = {100 - std::clamp(mf.mix_b_percent, 0, 100), std::clamp(mf.mix_b_percent, 0, 100)};
    return weights;
}

static bool local_z_gradient_mixed_definition(const MixedFilament& definition)
{
    if (!local_z_eligible_mixed_definition(definition) || !definition.gradient_enabled)
        return false;

    const MixedFilament* pair = &definition;
    return pair && pair->component_a != pair->component_b;
}

static std::vector<int> local_z_continuous_layer_range(std::vector<int> layers)
{
    if (layers.empty())
        return {};

    std::sort(layers.begin(), layers.end());
    layers.erase(std::unique(layers.begin(), layers.end()), layers.end());

    std::vector<int> out;
    out.reserve(size_t(layers.back() - layers.front() + 1));
    for (int layer = layers.front(); layer <= layers.back(); ++layer)
        out.emplace_back(layer);
    return out;
}

static std::vector<double> build_local_z_gradient_stop_positions(const MixedFilament& definition,
                                                                 size_t               num_physical,
                                                                 size_t               component_count)
{
    const auto stops = mixed_gradient_stops(definition, num_physical);
    return {stops.begin(), stops.end()};
}

static bool local_z_direct_multicolor_definition(const MixedFilament&       definition,
                                                 size_t                     num_physical,
                                                 std::vector<unsigned int>* component_ids     = nullptr,
                                                 std::vector<int>*          component_weights = nullptr)
{
    if (!local_z_eligible_mixed_definition(definition) || definition.gradient_enabled)
        return false;

    const std::vector<unsigned int> ids = decode_blend_component_ids(definition, num_physical);
    if (ids.size() < 3)
        return false;

    if (component_ids != nullptr)
        *component_ids = ids;
    if (component_weights != nullptr) {
        std::vector<int> weights = decode_blend_component_weights(definition, num_physical, ids.size());
        if (weights.empty())
            weights.assign(ids.size(), 1);
        *component_weights = std::move(weights);
    }
    return true;
}

struct LocalZActivePair
{
    unsigned int component_a               = 0;
    unsigned int component_b               = 0;
    int          mix_b_percent             = 50;
    bool         uses_layer_cycle_sequence = false;
    bool         single_component          = false;

    bool valid_pair(size_t num_physical) const
    {
        return component_a > 0 && component_a <= num_physical && component_b > 0 && component_b <= num_physical &&
               (component_a != component_b || single_component);
    }
};

static void local_z_orient_pair_to_follow_previous(LocalZActivePair& pair, unsigned int previous_extruder)
{
    if (pair.single_component)
        return;

    // Gradient Local-Z rows use B/A pass order. If the previous emitted pass
    // was B, flip the pair so the next nominal layer starts with the other
    // component and does not create a doubled physical layer at the boundary.
    if (previous_extruder != 0 && previous_extruder == pair.component_b && previous_extruder != pair.component_a) {
        std::swap(pair.component_a, pair.component_b);
        pair.mix_b_percent = std::clamp(100 - pair.mix_b_percent, 1, 99);
    }
}

static bool local_z_gradient_active_pair_for_progress(const std::vector<unsigned int>& ids,
                                                      const std::vector<double>&       stop_positions,
                                                      double                           progress,
                                                      double                           middle_window_fraction,
                                                      LocalZActivePair&                pair_out,
                                                      const std::vector<float>&        solid_widths)
{
    if (ids.size() < 2)
        return false;
    MixedFilament entry;
    entry.gradient_component_ids = MixedFilamentManager::encode_gradient_component_ids(ids);
    entry.gradient_stop_positions.assign(stop_positions.begin(), stop_positions.end());
    entry.gradient_solid_widths = solid_widths;
    const auto sample         = sample_mixed_gradient(entry, MixedFilamentManager::kMaxPhysicalFilaments, progress, middle_window_fraction);
    pair_out                  = {};
    pair_out.component_a      = sample.component_a;
    pair_out.component_b      = sample.component_b;
    pair_out.mix_b_percent    = sample.mix_b_percent;
    pair_out.single_component = sample.component_a == sample.component_b;
    return sample.component_a != 0;
}

static void append_local_z_pair_option(
    std::vector<LocalZActivePair>& out, unsigned int component_a, unsigned int component_b, int weight_a, int weight_b)
{
    if (component_a == 0 || component_b == 0 || component_a == component_b)
        return;

    LocalZActivePair pair;
    pair.component_a               = component_a;
    pair.component_b               = component_b;
    pair.uses_layer_cycle_sequence = true;

    const int safe_weight_a = std::max(0, weight_a);
    const int safe_weight_b = std::max(0, weight_b);
    const int pair_total    = std::max(1, safe_weight_a + safe_weight_b);
    pair.mix_b_percent      = std::clamp(int(std::lround(100.0 * double(safe_weight_b) / double(pair_total))), 1, 99);
    out.emplace_back(pair);
}

static std::vector<LocalZActivePair> build_local_z_pair_cycle_for_definition(const MixedFilament& definition, size_t num_physical)
{
    std::vector<LocalZActivePair> pair_options;
    if (definition.deleted || num_physical == 0 || definition.gradient_enabled)
        return pair_options;

    const std::vector<unsigned int> blend_ids = decode_blend_component_ids(definition, num_physical);
    if (blend_ids.size() < 3)
        return pair_options;

    std::vector<int> gradient_weights = decode_blend_component_weights(definition, num_physical, blend_ids.size());
    if (gradient_weights.empty())
        gradient_weights.assign(blend_ids.size(), 1);

    std::vector<int> pair_weights;
    if (blend_ids.size() >= 4) {
        append_local_z_pair_option(pair_options, blend_ids[0], blend_ids[1], gradient_weights[0], gradient_weights[1]);
        append_local_z_pair_option(pair_options, blend_ids[2], blend_ids[3], gradient_weights[2], gradient_weights[3]);
        pair_weights.emplace_back(std::max(1, gradient_weights[0] + gradient_weights[1]));
        pair_weights.emplace_back(std::max(1, gradient_weights[2] + gradient_weights[3]));
    } else {
        append_local_z_pair_option(pair_options, blend_ids[0], blend_ids[1], gradient_weights[0], gradient_weights[1]);
        append_local_z_pair_option(pair_options, blend_ids[0], blend_ids[2], gradient_weights[0], gradient_weights[2]);
        append_local_z_pair_option(pair_options, blend_ids[1], blend_ids[2], gradient_weights[1], gradient_weights[2]);
        pair_weights.emplace_back(std::max(1, gradient_weights[0] + gradient_weights[1]));
        pair_weights.emplace_back(std::max(1, gradient_weights[0] + gradient_weights[2]));
        pair_weights.emplace_back(std::max(1, gradient_weights[1] + gradient_weights[2]));
    }

    if (pair_options.size() < 2 || pair_options.size() != pair_weights.size())
        return {};

    std::vector<unsigned int> pair_ids(pair_options.size(), 0);
    for (size_t idx = 0; idx < pair_ids.size(); ++idx)
        pair_ids[idx] = unsigned(idx + 1);

    const size_t                    max_pair_layers = definition.local_z_max_sublayers >= 2 ?
                                                          std::max<size_t>(1, size_t(definition.local_z_max_sublayers) / 2) :
                                                          size_t(0);
    const std::vector<unsigned int> pair_sequence   = build_weighted_gradient_sequence(pair_ids, pair_weights, max_pair_layers);
    if (pair_sequence.empty())
        return {};

    std::vector<LocalZActivePair> out;
    out.reserve(pair_sequence.size());
    for (const unsigned int pair_token : pair_sequence) {
        if (pair_token < 1 || pair_token > pair_options.size())
            continue;
        out.emplace_back(pair_options[size_t(pair_token - 1)]);
    }
    return out;
}

static std::vector<double> build_local_z_direct_multicolor_pass_heights(const MixedFilament&    definition,
                                                                        const std::vector<int>& component_weights,
                                                                        double                  base_height,
                                                                        double                  min_sublayer_height,
                                                                        size_t                  component_count)
{
    if (base_height <= EPSILON || component_count == 0)
        return {};

    const double lo         = std::max<double>(0.01, min_sublayer_height);
    const double hi         = std::max<double>(lo, base_height);
    const size_t min_passes = size_t(std::max<double>(1.0, std::ceil((base_height - EPSILON) / hi)));
    const size_t max_passes = size_t(std::max<double>(1.0, std::floor((base_height + EPSILON) / lo)));
    if (max_passes == 0)
        return {base_height};

    size_t pass_limit = max_passes;
    if (definition.local_z_max_sublayers >= 2)
        pass_limit = std::min(pass_limit, size_t(std::max(2, definition.local_z_max_sublayers)));
    pass_limit = std::max(pass_limit, min_passes);

    std::vector<int> positive_weights;
    positive_weights.reserve(component_weights.size());
    for (const int weight : component_weights)
        if (weight > 0)
            positive_weights.emplace_back(weight);
    if (positive_weights.empty())
        positive_weights.assign(component_count, 1);

    const int           total_weight = std::max(1, std::accumulate(positive_weights.begin(), positive_weights.end(), 0));
    std::vector<double> component_targets;
    component_targets.reserve(positive_weights.size());
    size_t ideal_passes = 0;
    for (const int weight : positive_weights) {
        const double target = base_height * double(weight) / double(total_weight);
        component_targets.emplace_back(target);
        ideal_passes += size_t(std::max<double>(1.0, std::ceil((target - EPSILON) / hi)));
    }

    const size_t preferred_passes = std::max(component_targets.size(), ideal_passes);
    const size_t desired_passes   = std::min(std::max(preferred_passes, min_passes), pass_limit);

    std::vector<double> bins = component_targets;
    while (bins.size() > desired_passes) {
        std::sort(bins.begin(), bins.end());
        const double merged = bins[0] + bins[1];
        bins.erase(bins.begin(), bins.begin() + 2);
        bins.emplace_back(merged);
    }

    while (bins.size() < desired_passes) {
        auto it = std::max_element(bins.begin(), bins.end());
        if (it == bins.end())
            break;
        const double value = *it;
        if (value < 2.0 * lo - EPSILON)
            break;
        double first  = std::clamp(value * 0.5, lo, value - lo);
        double second = value - first;
        if (first < lo - EPSILON || second < lo - EPSILON)
            break;
        *it = first;
        bins.emplace_back(second);
    }

    if (bins.empty())
        return build_uniform_local_z_pass_heights(base_height, lo, desired_passes);

    std::sort(bins.begin(), bins.end(), std::greater<double>());
    for (double& value : bins)
        value = std::clamp(value, lo, hi);
    if (fit_pass_heights_to_interval(bins, base_height, lo, hi))
        return bins;

    for (size_t pass_count = desired_passes; pass_count >= min_passes; --pass_count) {
        std::vector<double> exact = build_uniform_local_z_pass_heights_exact(base_height, min_sublayer_height, pass_count);
        if (!exact.empty())
            return exact;
        if (pass_count == min_passes)
            break;
    }

    return build_uniform_local_z_pass_heights(base_height, lo, desired_passes);
}

static std::vector<unsigned int> build_local_z_direct_multicolor_sequence(const std::vector<unsigned int>& component_ids,
                                                                          const std::vector<int>&          component_weights,
                                                                          const std::vector<double>&       pass_heights,
                                                                          std::vector<double>&             carry_error_mm)
{
    if (component_ids.empty() || pass_heights.empty())
        return {};

    std::vector<unsigned int> filtered_ids;
    std::vector<int>          filtered_weights;
    filtered_ids.reserve(component_ids.size());
    filtered_weights.reserve(component_ids.size());
    for (size_t idx = 0; idx < component_ids.size(); ++idx) {
        const int weight = idx < component_weights.size() ? std::max(0, component_weights[idx]) : 0;
        if (weight <= 0)
            continue;
        filtered_ids.emplace_back(component_ids[idx]);
        filtered_weights.emplace_back(weight);
    }
    if (filtered_ids.empty()) {
        filtered_ids = component_ids;
        filtered_weights.assign(component_ids.size(), 1);
    }
    if (filtered_ids.empty())
        return {};

    if (carry_error_mm.size() != filtered_ids.size())
        carry_error_mm.assign(filtered_ids.size(), 0.0);

    const double total_height = std::accumulate(pass_heights.begin(), pass_heights.end(), 0.0);
    const int    total_weight = std::max(1, std::accumulate(filtered_weights.begin(), filtered_weights.end(), 0));

    std::vector<double> desired_heights(filtered_ids.size(), 0.0);
    for (size_t idx = 0; idx < filtered_ids.size(); ++idx)
        desired_heights[idx] = total_height * double(filtered_weights[idx]) / double(total_weight) + carry_error_mm[idx];

    std::vector<double>       assigned_heights(filtered_ids.size(), 0.0);
    std::vector<unsigned int> sequence;
    sequence.reserve(pass_heights.size());
    int previous_choice = -1;

    for (const double pass_height : pass_heights) {
        size_t best_idx   = 0;
        double best_score = -std::numeric_limits<double>::infinity();
        double best_need  = -std::numeric_limits<double>::infinity();
        for (size_t idx = 0; idx < filtered_ids.size(); ++idx) {
            const double remaining_need = desired_heights[idx] - assigned_heights[idx];
            double       score          = remaining_need;
            if (int(idx) == previous_choice)
                score -= 0.35 * pass_height;

            if (score > best_score + 1e-9 || (std::abs(score - best_score) <= 1e-9 &&
                                              (remaining_need > best_need + 1e-9 || (std::abs(remaining_need - best_need) <= 1e-9 &&
                                                                                     filtered_ids[idx] < filtered_ids[best_idx])))) {
                best_idx   = idx;
                best_score = score;
                best_need  = remaining_need;
            }
        }

        assigned_heights[best_idx] += pass_height;
        previous_choice = int(best_idx);
        sequence.emplace_back(filtered_ids[best_idx]);
    }

    for (size_t idx = 0; idx < filtered_ids.size(); ++idx)
        carry_error_mm[idx] = desired_heights[idx] - assigned_heights[idx];

    const double error_sum = std::accumulate(carry_error_mm.begin(), carry_error_mm.end(), 0.0);
    if (!carry_error_mm.empty() && std::abs(error_sum) > 1e-9) {
        const double correction = error_sum / double(carry_error_mm.size());
        for (double& value : carry_error_mm)
            value -= correction;
    }

    return sequence;
}

struct LocalZIndependentDirectPass
{
    unsigned int extruder_id{0};
    double       height{0.0};
};

static std::vector<LocalZIndependentDirectPass> build_local_z_independent_direct_cadence(const std::vector<unsigned int>& component_ids,
                                                                                         const std::vector<int>&          component_weights,
                                                                                         const PrintConfig& print_config)
{
    std::vector<LocalZIndependentDirectPass> cadence;
    if (component_ids.empty())
        return cadence;

    // Scale the complete ratio until every participating nozzle can print its share.
    double height_per_weight = 0.0;
    for (size_t idx = 0; idx < component_ids.size(); ++idx) {
        const int weight = idx < component_weights.size() ? component_weights[idx] : 0;
        if (component_ids[idx] > 0 && weight > 0)
            height_per_weight = std::max(height_per_weight,
                                         Slicing::min_layer_height_from_nozzle(print_config, component_ids[idx]) / double(weight));
    }
    for (size_t idx = 0; idx < component_ids.size(); ++idx) {
        const int weight = idx < component_weights.size() ? component_weights[idx] : 0;
        if (component_ids[idx] == 0 || weight <= 0)
            continue;

        const double total_component_height = height_per_weight * double(weight);
        const double max_layer_height       = Slicing::max_layer_height_from_nozzle(print_config, component_ids[idx]);
        const size_t split_count            = std::max<size_t>(1, size_t(std::ceil(total_component_height / max_layer_height - EPSILON)));
        const double split_height           = total_component_height / double(split_count);
        for (size_t split_idx = 0; split_idx < split_count; ++split_idx)
            cadence.push_back(LocalZIndependentDirectPass{component_ids[idx], split_height});
    }
    return cadence;
}

static void append_local_z_independent_component_height(std::vector<LocalZIndependentDirectPass>& cadence,
                                                        unsigned int                              component_id,
                                                        double                                    total_height,
                                                        const PrintConfig&                        print_config)
{
    if (component_id == 0 || total_height <= EPSILON)
        return;

    const double max_layer_height = Slicing::max_layer_height_from_nozzle(print_config, component_id);
    const size_t split_count      = std::max<size_t>(1, size_t(std::ceil(total_height / max_layer_height - EPSILON)));
    const double split_height     = total_height / double(split_count);
    for (size_t split_idx = 0; split_idx < split_count; ++split_idx)
        cadence.push_back(LocalZIndependentDirectPass{component_id, split_height});
}

static std::vector<LocalZIndependentDirectPass> build_local_z_independent_gradient_cadence(const MixedGradientLocalZSample& sample,
                                                                                           double             available_height,
                                                                                           unsigned int       previous_extruder,
                                                                                           const PrintConfig& print_config)
{
    std::vector<LocalZIndependentDirectPass> cadence;
    if (available_height <= EPSILON || sample.mix.component_a == 0 || sample.mix.component_b == 0)
        return cadence;

    LocalZActivePair pair;
    pair.component_a      = sample.mix.component_a;
    pair.component_b      = sample.mix.component_b;
    pair.mix_b_percent    = sample.mix.mix_b_percent;
    pair.single_component = pair.component_a == pair.component_b;
    double height_a       = sample.height_a;
    double height_b       = sample.height_b;
    if (height_a + height_b > available_height) {
        const auto clipped = mixed_filament_local_z_pair_heights(available_height,
                                                                 Slicing::min_layer_height_from_nozzle(print_config, pair.component_a),
                                                                 Slicing::min_layer_height_from_nozzle(print_config, pair.component_b),
                                                                 pair.mix_b_percent);
        height_a           = clipped.first;
        height_b           = clipped.second;
    }
    local_z_orient_pair_to_follow_previous(pair, previous_extruder);
    if (pair.component_a != sample.mix.component_a)
        std::swap(height_a, height_b);
    // Retain the established B/A order and per-extruder maximum-height splitting.
    append_local_z_independent_component_height(cadence, pair.component_b, height_b, print_config);
    append_local_z_independent_component_height(cadence, pair.component_a, height_a, print_config);
    return cadence;
}

static LocalZActivePair derive_local_z_active_pair(const MixedFilament&                 definition,
                                                   const std::vector<LocalZActivePair>& pair_cycle,
                                                   size_t                               num_physical,
                                                   int                                  cadence_index)
{
    LocalZActivePair out;

    if (!pair_cycle.empty()) {
        const int    cycle_i = int(pair_cycle.size());
        const size_t pos     = size_t(((cadence_index % cycle_i) + cycle_i) % cycle_i);
        return pair_cycle[pos];
    }

    const MixedFilament pair      = definition;
    out.component_a               = pair.component_a;
    out.component_b               = pair.component_b;
    out.mix_b_percent             = pair.mix_b_percent;
    out.uses_layer_cycle_sequence = false;
    return out;
}

std::vector<uint8_t> local_z_enabled_mixed_rows(const Print& print)
{
    const PrintConfig&        print_cfg = print.config();
    const DynamicPrintConfig& full_cfg  = print.full_print_config();
    const bool   global_local_z         = bool_from_full_config(full_cfg, "dithering_local_z_mode", print_cfg.dithering_local_z_mode.value);
    const size_t num_physical           = print_cfg.filament_colour.size();
    const std::vector<MixedFilament> definitions = print.mixed_filament_manager().mixed_filament_legacy_rows();

    std::vector<uint8_t> enabled_rows(definitions.size(), uint8_t(0));
    for (size_t row_idx = 0; row_idx < definitions.size(); ++row_idx) {
        if (mixed_filament_definition_uses_local_z(definitions[row_idx], global_local_z))
            enabled_rows[row_idx] = uint8_t(1);
    }
    return enabled_rows;
}

static std::vector<std::vector<ExPolygons>> whole_object_local_z_segmentation_by_mixed_wall(const PrintObject& print_object,
                                                                                            const std::vector<uint8_t>& local_z_enabled_rows)
{
    std::vector<std::vector<ExPolygons>> segmentation;

    const Print* print = print_object.print();
    if (print == nullptr || print_object.layer_count() == 0)
        return segmentation;

    const size_t num_physical = print->config().filament_colour.size();
    const size_t num_total    = print->mixed_filament_manager().total_filaments(num_physical);
    if (num_total <= num_physical)
        return segmentation;

    segmentation.assign(print_object.layer_count(), std::vector<ExPolygons>(num_total + 1));
    const MixedFilamentManager& mixed_mgr           = print->mixed_filament_manager();
    size_t                      mixed_region_layers = 0;
    size_t                      mixed_region_count  = 0;

    for (size_t layer_id = 0; layer_id < print_object.layer_count(); ++layer_id) {
        const Layer& layer                  = *print_object.get_layer(int(layer_id));
        bool         layer_has_mixed_region = false;
        for (int region_id = 0; region_id < layer.region_count(); ++region_id) {
            const LayerRegion* layerm = layer.get_region(region_id);
            if (layerm == nullptr || layerm->slices.empty())
                continue;

            const unsigned int filament_id = unsigned(std::max(0, layerm->region().config().wall_filament.value));
            if (!mixed_mgr.is_mixed(filament_id, num_physical))
                continue;
            const int mixed_idx = mixed_mgr.mixed_index_from_filament_id(filament_id, num_physical);
            if (mixed_idx < 0 || size_t(mixed_idx) >= local_z_enabled_rows.size() || local_z_enabled_rows[size_t(mixed_idx)] == 0)
                continue;
            if (filament_id >= segmentation[layer_id].size())
                continue;

            ExPolygons state_masks = to_expolygons(layerm->slices.surfaces);
            if (state_masks.empty())
                continue;

            append(segmentation[layer_id][filament_id], std::move(state_masks));
            layer_has_mixed_region = true;
            ++mixed_region_count;
        }

        if (layer_has_mixed_region) {
            ++mixed_region_layers;
            for (size_t channel_idx = num_physical + 1; channel_idx < segmentation[layer_id].size(); ++channel_idx) {
                ExPolygons& state_masks = segmentation[layer_id][channel_idx];
                if (state_masks.size() > 1)
                    state_masks = union_ex(state_masks);
            }
        }
    }

    if (mixed_region_count == 0)
        return {};

    BOOST_LOG_TRIVIAL(info) << "Local-Z whole-object wall segmentation prepared"
                            << " object=" << (print_object.model_object() ? print_object.model_object()->name : std::string("<unknown>"))
                            << " mixed_region_layers=" << mixed_region_layers << " mixed_region_count=" << mixed_region_count
                            << " physical_filaments=" << num_physical << " total_filaments=" << num_total;
    return segmentation;
}

std::vector<std::vector<ExPolygons>> local_z_planner_segmentation_with_whole_object_mixed_wall(
    const PrintObject&                          print_object,
    const std::vector<std::vector<ExPolygons>>& paint_segmentation,
    const std::vector<uint8_t>&                 local_z_enabled_rows,
    bool&                                       has_whole_object_scope)
{
    has_whole_object_scope = false;
    const Print* print     = print_object.print();
    if (print == nullptr || paint_segmentation.empty())
        return paint_segmentation;

    const size_t                         num_physical               = print->config().filament_colour.size();
    const MixedFilamentManager&          mixed_mgr                  = print->mixed_filament_manager();
    size_t                               excluded_physical_channels = 0;
    size_t                               excluded_mixed_channels    = 0;
    std::vector<std::vector<ExPolygons>> planner_paint_segmentation(paint_segmentation.size());
    for (size_t layer_id = 0; layer_id < paint_segmentation.size(); ++layer_id) {
        planner_paint_segmentation[layer_id].resize(paint_segmentation[layer_id].size());
        for (size_t channel_idx = 1; channel_idx < paint_segmentation[layer_id].size(); ++channel_idx) {
            const ExPolygons& state_masks = paint_segmentation[layer_id][channel_idx];
            if (state_masks.empty())
                continue;

            const unsigned int state_id               = segmentation_channel_filament_id(channel_idx);
            const bool         state_is_mixed         = mixed_mgr.is_mixed(state_id, num_physical);
            bool               mixed_row_uses_local_z = false;
            if (state_is_mixed) {
                const int mixed_idx    = mixed_mgr.mixed_index_from_filament_id(state_id, num_physical);
                mixed_row_uses_local_z = mixed_idx >= 0 && size_t(mixed_idx) < local_z_enabled_rows.size() &&
                                         local_z_enabled_rows[size_t(mixed_idx)] != 0;
            }
            if (!mixed_filament_local_z_painted_override_uses_planner(state_is_mixed, mixed_row_uses_local_z)) {
                if (state_is_mixed)
                    ++excluded_mixed_channels;
                else
                    ++excluded_physical_channels;
                continue;
            }
            planner_paint_segmentation[layer_id][channel_idx] = state_masks;
        }
    }

    std::vector<std::vector<ExPolygons>> augmented = whole_object_local_z_segmentation_by_mixed_wall(print_object, local_z_enabled_rows);
    if (augmented.empty())
        return planner_paint_segmentation;
    has_whole_object_scope = true;

    size_t overlay_layers           = 0;
    size_t overlay_mixed_channels   = 0;
    size_t physical_override_layers = 0;

    for (size_t layer_id = 0; layer_id < augmented.size() && layer_id < paint_segmentation.size(); ++layer_id) {
        if (augmented[layer_id].size() < paint_segmentation[layer_id].size())
            augmented[layer_id].resize(paint_segmentation[layer_id].size());

        ExPolygons painted_overrides;
        for (size_t channel_idx = 1; channel_idx < paint_segmentation[layer_id].size(); ++channel_idx) {
            const ExPolygons& state_masks = paint_segmentation[layer_id][channel_idx];
            if (!state_masks.empty())
                append(painted_overrides, state_masks);
        }
        if (painted_overrides.size() > 1)
            painted_overrides = union_ex(painted_overrides);

        bool layer_has_overlay = false;
        if (!painted_overrides.empty()) {
            bool clipped_for_physical_override = false;
            for (size_t channel_idx = num_physical + 1; channel_idx < augmented[layer_id].size(); ++channel_idx) {
                ExPolygons& state_masks = augmented[layer_id][channel_idx];
                if (state_masks.empty())
                    continue;
                const ExPolygons clipped_masks = diff_ex(state_masks, painted_overrides);
                if (clipped_masks.size() != state_masks.size())
                    clipped_for_physical_override = true;
                state_masks = clipped_masks;
            }
            if (clipped_for_physical_override)
                ++physical_override_layers;
            layer_has_overlay = true;
        }

        for (size_t channel_idx = 1; channel_idx < planner_paint_segmentation[layer_id].size(); ++channel_idx) {
            const ExPolygons& state_masks = planner_paint_segmentation[layer_id][channel_idx];
            if (state_masks.empty())
                continue;

            const unsigned int state_id = segmentation_channel_filament_id(channel_idx);
            if (channel_idx >= augmented[layer_id].size())
                augmented[layer_id].resize(channel_idx + 1);

            append(augmented[layer_id][channel_idx], state_masks);
            layer_has_overlay = true;
            if (mixed_mgr.is_mixed(state_id, num_physical))
                ++overlay_mixed_channels;
        }

        for (size_t channel_idx = num_physical + 1; channel_idx < augmented[layer_id].size(); ++channel_idx) {
            ExPolygons& state_masks = augmented[layer_id][channel_idx];
            if (state_masks.size() > 1)
                state_masks = union_ex(state_masks);
        }
        if (layer_has_overlay)
            ++overlay_layers;
    }

    if (overlay_layers > 0) {
        BOOST_LOG_TRIVIAL(info) << "Local-Z planner merged whole-object mixed wall masks with painted overrides"
                                << " object="
                                << (print_object.model_object() ? print_object.model_object()->name : std::string("<unknown>"))
                                << " overlay_layers=" << overlay_layers << " overlay_mixed_channels=" << overlay_mixed_channels
                                << " physical_override_layers=" << physical_override_layers
                                << " excluded_physical_channels=" << excluded_physical_channels
                                << " excluded_mixed_channels=" << excluded_mixed_channels;
    }
    return augmented;
}

static std::vector<ExPolygons> collect_local_z_fixed_state_masks_by_extruder(const std::vector<ExPolygons>& layer_segmentation,
                                                                             const size_t                   num_physical)
{
    std::vector<ExPolygons> masks_by_extruder(num_physical);
    for (size_t channel_idx = 1; channel_idx < layer_segmentation.size(); ++channel_idx) {
        const ExPolygons& state_masks = layer_segmentation[channel_idx];
        if (state_masks.empty())
            continue;

        const unsigned int state_id = segmentation_channel_filament_id(channel_idx);
        if (state_id == 0 || state_id > num_physical)
            continue;
        append(masks_by_extruder[state_id - 1], state_masks);
    }
    for (ExPolygons& masks : masks_by_extruder)
        if (masks.size() > 1)
            masks = union_ex(masks);
    return masks_by_extruder;
}

static std::vector<ExPolygons> build_local_z_transition_fixed_masks_for_pass(const std::vector<ExPolygons>& current_masks_by_extruder,
                                                                             const std::vector<ExPolygons>& prev_masks_by_extruder,
                                                                             const std::vector<ExPolygons>& next_masks_by_extruder,
                                                                             const size_t                   pass_idx,
                                                                             const size_t                   pass_count)
{
    if (pass_count <= 1)
        return current_masks_by_extruder;

    std::vector<ExPolygons> pass_masks_by_extruder(current_masks_by_extruder.size());
    const bool              is_lowest_pass  = pass_idx == 0;
    const bool              is_highest_pass = pass_idx + 1 >= pass_count;

    for (size_t extruder_idx = 0; extruder_idx < current_masks_by_extruder.size(); ++extruder_idx) {
        const ExPolygons& current_masks = current_masks_by_extruder[extruder_idx];
        if (current_masks.empty())
            continue;

        const ExPolygons prev_masks = extruder_idx < prev_masks_by_extruder.size() ? prev_masks_by_extruder[extruder_idx] : ExPolygons();
        const ExPolygons next_masks = extruder_idx < next_masks_by_extruder.size() ? next_masks_by_extruder[extruder_idx] : ExPolygons();

        const ExPolygons current_and_prev = prev_masks.empty() ? ExPolygons() : intersection_ex(current_masks, prev_masks);
        const ExPolygons current_and_next = next_masks.empty() ? ExPolygons() : intersection_ex(current_masks, next_masks);
        const ExPolygons persistent       = current_and_prev.empty() || current_and_next.empty() ?
                                                ExPolygons() :
                                                intersection_ex(current_and_prev, current_and_next);

        ExPolygons entering = current_and_next;
        if (!entering.empty() && !current_and_prev.empty())
            entering = diff_ex(entering, current_and_prev);

        ExPolygons exiting = current_and_prev;
        if (!exiting.empty() && !current_and_next.empty())
            exiting = diff_ex(exiting, current_and_next);

        ExPolygons covered;
        if (!persistent.empty())
            append(covered, persistent);
        if (!entering.empty())
            append(covered, entering);
        if (!exiting.empty())
            append(covered, exiting);
        if (covered.size() > 1)
            covered = union_ex(covered);

        const ExPolygons isolated = covered.empty() ? current_masks : diff_ex(current_masks, covered);

        ExPolygons assigned;
        if (!persistent.empty())
            append(assigned, persistent);
        if (is_lowest_pass && !exiting.empty())
            append(assigned, exiting);
        if (is_highest_pass) {
            if (!entering.empty())
                append(assigned, entering);
            if (!isolated.empty())
                append(assigned, isolated);
        }
        if (assigned.size() > 1)
            assigned = union_ex(assigned);
        pass_masks_by_extruder[extruder_idx] = std::move(assigned);
    }

    return pass_masks_by_extruder;
}

struct IndependentCadenceState
{
    bool                                     active{false};
    double                                   z_cursor{0.0};
    double                                   z_end{0.0};
    size_t                                   cadence_index{0};
    size_t                                   emitted_passes{0};
    std::vector<LocalZIndependentDirectPass> gradient_cadence;
    size_t                                   gradient_pass_index{0};
    unsigned int                             last_extruder{0};
};

struct LocalZRowState
{
    std::vector<double>     component_error;
    IndependentCadenceState independent;
    int                     cadence_index          = 0;
    int                     pair_cycle_index       = 0;
    uint8_t                 was_active             = 0;
    unsigned int            last_gradient_extruder = 0;
};

struct LocalZRow
{
    MixedFilament                            definition;
    double                                   min_sublayer_height = 0.01;
    uint8_t                                  uses_local_z = 0;
    uint8_t                                  is_gradient  = 0;
    std::vector<unsigned int>                gradient_components;
    std::vector<double>                      gradient_stops;
    std::vector<unsigned int>                direct_components;
    std::vector<int>                         direct_weights;
    std::vector<LocalZIndependentDirectPass> direct_cadence;
    uint8_t                                  uses_direct_solver = 0;
    std::vector<LocalZActivePair>            pair_cycle;
    uint8_t                                  uses_pair_cycle = 0;
    std::vector<int>                         gradient_layers;
    std::pair<double, double>                gradient_bounds = {};
    LocalZRowState                           state;
};

struct PreparedLocalZGeometry
{
    ExPolygons                mixed_masks, fixed_union;
    std::vector<ExPolygons>   row_masks;
    std::vector<unsigned int> row_ids;
    std::vector<uint8_t>      row_active;
    size_t                    mixed_state_count, dominant_mixed_idx;
    bool                      has_mixed_paint;
};

static PreparedLocalZGeometry prepare_local_z_geometry(const std::vector<std::vector<ExPolygons>>& segmentation,
                                                       const std::vector<LocalZRow>&               rows,
                                                       const std::vector<int>&                     mixed_rows,
                                                       size_t                                      num_physical,
                                                       bool                                        local_z_whole_objects,
                                                       size_t                                      layer_id,
                                                       const std::vector<ExPolygons>&              fixed_state_masks_by_extruder)
{
    bool                 has_mixed_paint = false;
    ExPolygons           mixed_masks;
    size_t               mixed_state_count = 0;
    std::vector<uint8_t> row_active_this_layer(rows.size(), uint8_t(0));
    size_t               dominant_mixed_idx  = size_t(-1);
    double               dominant_mixed_area = -1.0;
    for (size_t channel_idx = 0; channel_idx < segmentation[layer_id].size(); ++channel_idx) {
        const ExPolygons& state_masks = segmentation[layer_id][channel_idx];
        if (state_masks.empty())
            continue;

        const int mixed_idx = mixed_rows[channel_idx];
        if (mixed_idx < 0 || size_t(mixed_idx) >= rows.size())
            continue;
        if (rows[size_t(mixed_idx)].uses_local_z == 0)
            continue;
        const MixedFilament& definition = rows[size_t(mixed_idx)].definition;
        if (!local_z_eligible_mixed_definition(definition))
            continue;
        has_mixed_paint                          = true;
        row_active_this_layer[size_t(mixed_idx)] = uint8_t(1);
        ++mixed_state_count;
        append(mixed_masks, state_masks);

        const double mixed_area = std::abs(area(state_masks));
        if (mixed_area > dominant_mixed_area) {
            dominant_mixed_area = mixed_area;
            dominant_mixed_idx  = size_t(mixed_idx);
        }
    }
    if (!mixed_masks.empty())
        mixed_masks = union_ex(mixed_masks);
    if (layer_id == 0)
        has_mixed_paint = false;

    std::vector<ExPolygons>   row_state_masks(rows.size());
    std::vector<unsigned int> row_state_ids(rows.size(), 0);
    for (size_t channel_idx = 0; channel_idx < segmentation[layer_id].size(); ++channel_idx) {
        const ExPolygons& state_masks = segmentation[layer_id][channel_idx];
        if (state_masks.empty())
            continue;
        const unsigned int state_id = segmentation_channel_filament_id(channel_idx);
        if (state_id >= 1 && state_id <= num_physical)
            continue;
        const int mixed_idx = mixed_rows[channel_idx];
        if (mixed_idx < 0 || size_t(mixed_idx) >= rows.size())
            continue;
        const size_t row_idx = size_t(mixed_idx);
        if (row_active_this_layer[row_idx] == 0 || !local_z_eligible_mixed_definition(rows[row_idx].definition))
            continue;
        row_state_ids[row_idx] = state_id;
        append(row_state_masks[row_idx], state_masks);
    }
    for (ExPolygons& state_masks : row_state_masks)
        if (state_masks.size() > 1)
            state_masks = union_ex(state_masks);

    ExPolygons fixed_state_masks_union;
    for (const ExPolygons& state_masks : fixed_state_masks_by_extruder)
        if (!state_masks.empty())
            append(fixed_state_masks_union, state_masks);
    if (fixed_state_masks_union.size() > 1)
        fixed_state_masks_union = union_ex(fixed_state_masks_union);
    if (has_mixed_paint && local_z_whole_objects && !fixed_state_masks_union.empty()) {
        append(mixed_masks, fixed_state_masks_union);
        if (mixed_masks.size() > 1)
            mixed_masks = union_ex(mixed_masks);
    }
    if (local_z_whole_objects && !fixed_state_masks_union.empty()) {
        constexpr double LOCAL_Z_WHOLE_OBJECT_FIXED_GUARD_MM = 0.10;
        ExPolygons       fixed_state_guard_masks = offset_ex(fixed_state_masks_union, float(scale_(LOCAL_Z_WHOLE_OBJECT_FIXED_GUARD_MM)));
        if (fixed_state_guard_masks.empty())
            fixed_state_guard_masks = fixed_state_masks_union;
        else if (fixed_state_guard_masks.size() > 1)
            fixed_state_guard_masks = union_ex(fixed_state_guard_masks);

        for (ExPolygons& state_masks : row_state_masks) {
            if (state_masks.empty())
                continue;
            state_masks = diff_ex(state_masks, fixed_state_guard_masks);
            if (state_masks.size() > 1)
                state_masks = union_ex(state_masks);
        }
    }

    return PreparedLocalZGeometry{std::move(mixed_masks),
                                  std::move(fixed_state_masks_union),
                                  std::move(row_state_masks),
                                  std::move(row_state_ids),
                                  std::move(row_active_this_layer),
                                  mixed_state_count,
                                  dominant_mixed_idx,
                                  has_mixed_paint};
}

struct LocalZSettings
{
    bool     local_z_mode;
    bool     local_z_whole_objects;
    bool     local_z_preserve_first_layer;
    bool     local_z_direct_multicolor;
    bool     local_z_independent_layer_height;
    coordf_t preferred_a;
    coordf_t preferred_b;
    coordf_t gradient_nominal_height;
    double   gradient_middle_window_fraction;
};

static LocalZSettings resolve_local_z_settings(const Print& print, bool whole_object_scope_active)
{
    const DynamicPrintConfig& full_cfg  = print.full_print_config();
    const PrintConfig&        print_cfg = print.config();
    const bool local_z_mode             = bool_from_full_config(full_cfg, "dithering_local_z_mode", print_cfg.dithering_local_z_mode.value);
    const bool global_full_domain       = bool_from_full_config(full_cfg, "dithering_local_z_whole_objects",
                                                                print_cfg.dithering_local_z_whole_objects.value);
    const bool local_z_whole_objects    = mixed_filament_local_z_uses_full_domain(global_full_domain, whole_object_scope_active);
    const bool local_z_preserve_first_layer     = bool_from_full_config(full_cfg, "dithering_local_z_preserve_first_layer",
                                                                        print_cfg.dithering_local_z_preserve_first_layer.value);
    const bool local_z_direct_multicolor        = bool_from_full_config(full_cfg, "dithering_local_z_direct_multicolor",
                                                                        print_cfg.dithering_local_z_direct_multicolor.value);
    const bool local_z_independent_layer_height = local_z_direct_multicolor &&
                                                  (local_z_mode ||
                                                   bool_from_full_config(full_cfg, "dithering_local_z_independent_layer_height",
                                                                         print_cfg.dithering_local_z_independent_layer_height.value));
    coordf_t preferred_a             = float_from_full_config(full_cfg, "mixed_color_layer_height_a",
                                                              coordf_t(print_cfg.mixed_color_layer_height_a.value));
    coordf_t preferred_b             = float_from_full_config(full_cfg, "mixed_color_layer_height_b",
                                                              coordf_t(print_cfg.mixed_color_layer_height_b.value));
    coordf_t gradient_nominal_height = float_from_full_config(full_cfg, "dithering_local_z_gradient_layer_height",
                                                              coordf_t(print_cfg.dithering_local_z_gradient_layer_height.value));
    coordf_t gradient_middle_filament_window =
        float_from_full_config(full_cfg, "dithering_local_z_gradient_middle_filament_window",
                               coordf_t(print_cfg.dithering_local_z_gradient_middle_filament_window.value));
    preferred_a                                  = std::max<coordf_t>(0.f, preferred_a);
    preferred_b                                  = std::max<coordf_t>(0.f, preferred_b);
    gradient_nominal_height                      = std::max<coordf_t>(gradient_nominal_height, 0.01);
    gradient_middle_filament_window              = std::clamp<coordf_t>(gradient_middle_filament_window, 0.f, 100.f);
    const double gradient_middle_window_fraction = double(gradient_middle_filament_window) / 100.0;

    return {local_z_mode,
            local_z_whole_objects,
            local_z_preserve_first_layer,
            local_z_direct_multicolor,
            local_z_independent_layer_height,
            preferred_a,
            preferred_b,
            gradient_nominal_height,
            gradient_middle_window_fraction};
}

static std::vector<LocalZRow> prepare_local_z_rows(const Print& print, const LocalZSettings& settings)
{
    const auto&            print_cfg    = print.config();
    const size_t           num_physical = print_cfg.filament_colour.size();
    const auto&            definitions  = print.mixed_filament_manager().mixed_filament_legacy_rows();
    std::vector<LocalZRow> rows(definitions.size());
    const bool             automatic_heights = settings.preferred_a <= EPSILON && settings.preferred_b <= EPSILON;
    for (size_t i = 0; i < rows.size(); ++i) {
        auto& row        = rows[i];
        row.definition   = definitions[i];
        row.uses_local_z = mixed_filament_definition_uses_local_z(row.definition, settings.local_z_mode);
        row.is_gradient  = row.uses_local_z && local_z_gradient_mixed_definition(row.definition);
        if (row.is_gradient) {
            row.gradient_components = mixed_gradient_components(row.definition, num_physical);
            row.gradient_stops      = build_local_z_gradient_stop_positions(row.definition, num_physical, row.gradient_components.size());
        }
        if (settings.local_z_direct_multicolor && automatic_heights &&
            local_z_direct_multicolor_definition(row.definition, num_physical, &row.direct_components, &row.direct_weights)) {
            row.uses_direct_solver = true;
            row.state.component_error.assign(row.direct_components.size(), 0.0);
            row.direct_cadence = build_local_z_independent_direct_cadence(row.direct_components, row.direct_weights, print_cfg);
        }
        if (settings.local_z_independent_layer_height && automatic_heights && row.direct_cadence.empty() && row.uses_local_z &&
            local_z_eligible_mixed_definition(row.definition) && !row.definition.gradient_enabled) {
            const auto component_ids = decode_blend_component_ids(row.definition, num_physical);
            if (component_ids.size() >= 2) {
                auto component_weights = decode_blend_component_weights(row.definition, num_physical, component_ids.size());
                if (component_weights.empty())
                    component_weights.assign(component_ids.size(), 1);
                row.direct_cadence = build_local_z_independent_direct_cadence(component_ids, component_weights, print_cfg);
            }
        }
        const auto component_ids     = row.is_gradient ? row.gradient_components : decode_blend_component_ids(row.definition, num_physical);
        const auto component_weights = decode_blend_component_weights(row.definition, num_physical, component_ids.size());
        for (size_t component = 0; component < component_ids.size(); ++component) {
            if (row.is_gradient || component_weights.empty() || component_weights[component] > 0)
                row.min_sublayer_height = std::max(row.min_sublayer_height,
                                                   Slicing::min_layer_height_from_nozzle(print_cfg, component_ids[component]));
        }
        if (!row.uses_direct_solver) {
            row.pair_cycle      = build_local_z_pair_cycle_for_definition(row.definition, num_physical);
            row.uses_pair_cycle = !row.pair_cycle.empty();
        }
    }

    return rows;
}

// The bottom of the next pass on an island above a gap, until it joins the row's cadence.
struct LocalZIslandStart
{
    ExPolygon mask;
    double    bottom;
};

// What one independent Local-Z row printed on a layer, for the rows that take its place on the next layer.
struct LocalZIndependentRowFootprint
{
    // All islands of the row.
    ExPolygons masks;
    // Where the stack of the row stops, at or below the top of the layer.
    double top{0.0};
    // The islands that end on this layer. Their stack was closed at the top of the layer instead.
    ExPolygons closed;
    // The other islands, if some are closed.
    ExPolygons open;
    std::vector<LocalZIslandStart> starts;

    const ExPolygons& open_masks() const { return closed.empty() ? masks : open; }
};

bool local_z_island_overlaps(const ExPolygons& masks, const ExPolygon& island)
{
    const Points& points = island.contour.points;
    if (masks.empty() || points.size() < 3)
        return false;

    // A point strictly inside both regions proves an area overlap. Stay clear of edges and holes
    // by two scaled units to leave room for Clipper's integer rounding.
    const auto shared_interior = [&](const Point& p) {
        const auto inside = [&](const ExPolygon& mask) { return mask.contains(p, false) && !mask.on_boundary(p, 2.); };
        return inside(island) && std::any_of(masks.begin(), masks.end(), inside);
    };

    const BoundingBox bounds = get_extents(island);
    const Point       center = lerp(bounds.min, bounds.max, 0.5);
    if (shared_interior(center))
        return true;

    // The center may lie outside a curved or hollow patch. Sample near four contour vertices,
    // moving a small fraction toward the center to avoid testing the boundary itself.
    constexpr size_t samples = 4;
    for (size_t i = 0; i < samples; ++i)
        if (shared_interior(lerp(points[i * points.size() / samples], center, 1. / 16.)))
            return true;

    // Missed probes say nothing about thin overlaps, touching edges or a real gap.
    return !intersection_ex(masks, island).empty();
}

static std::vector<LocalZIslandStart> local_z_island_starts(const LocalZIndependentRowFootprint& previous,
                                                            const ExPolygons&                    islands,
                                                            const Layer&                         layer,
                                                            const double                         row_cursor)
{
    std::vector<LocalZIslandStart> starts;
    const double                   bottom  = layer.print_z - layer.height;
    const bool                     lagging = row_cursor < bottom - EPSILON;
    if (!layer.lower_layer || (previous.starts.empty() && (!lagging || islands == previous.masks)))
        return starts;

    for (const ExPolygon& island : islands) {
        const auto pending = std::find_if(previous.starts.begin(), previous.starts.end(),
                                          [&](const LocalZIslandStart& start) { return !intersection_ex(start.mask, island).empty(); });
        if (pending != previous.starts.end())
            starts.push_back({island, pending->bottom});
        // A change of paint on existing material is handled by the colour-zone takeover logic below.
        else if (lagging && !local_z_island_overlaps(layer.lower_layer->lslices, island))
            starts.push_back({island, bottom});
    }
    return starts;
}

// Independent Local-Z rows each advance their own Z cursor, which may lag below the bottom of the current layer.
// This is the area such a row covers on the current layer and did not own on the previous one, where it belonged to
// another colour zone that reaches above the Z the row resumes at: the row's next pass would be printed into that
// zone. A zone is the mask of another row, or a painted zone that is printed at the nominal layer height (a solid
// colour, or a mix that is not subdivided).
struct LocalZTakenOverArea
{
    // Without the parts narrower than twice LOCAL_Z_PERIMETER_MASK_EXPAND_MM.
    ExPolygons masks;
    // Everything that changes hands, narrow parts included.
    ExPolygons all;
    float      growth{0.f};

    bool empty() const { return masks.empty(); }

    // The part of one zone island that is taken over.
    // ends: the island ends on this layer, nothing is left of it beside the taken-over area. Otherwise the island
    // continues and gives up a step of its edge.
    ExPolygons under(const ExPolygon& island, bool& ends) const
    {
        const ExPolygons whole{island};
        ExPolygons       taken = intersection_ex(whole, masks);
        ends                   = false;
        if (taken.empty())
            return taken;
        // Leftovers narrower than LOCAL_Z_PERIMETER_MASK_EXPAND_MM do not count.
        ExPolygons rest = diff_ex(whole, all);
        if (!rest.empty())
            rest = opening_ex(rest, 0.5f * growth);
        ends = rest.empty();
        return taken;
    }
};

static LocalZTakenOverArea local_z_area_taken_over_by_resuming_row(const LocalZInterval&                             previous_interval,
                                                                   size_t                                            row_idx,
                                                                   const ExPolygons&                                 row_masks,
                                                                   const std::vector<LocalZIndependentRowFootprint>& previous_rows,
                                                                   double                                            row_z_cursor,
                                                                   const LocalZNominalZones&                         nominal_zones)
{
    LocalZTakenOverArea taken;
    if (row_idx >= previous_rows.size() || row_masks.empty())
        return taken;
    if (!previous_interval.independent_layer_height || previous_interval.z_hi <= row_z_cursor + EPSILON)
        return taken;

    // Everything the other rows and the nominal zones printed above the cursor on the previous layer.
    ExPolygons other_zones;
    for (size_t other_idx = 0; other_idx < previous_rows.size(); ++other_idx) {
        const LocalZIndependentRowFootprint& other = previous_rows[other_idx];
        if (other_idx == row_idx)
            continue;
        // Closed islands reach the top of the previous layer, which is above the cursor.
        append(other_zones, other.top > row_z_cursor + EPSILON ? other.masks : other.closed);
    }
    for (const LocalZNominalZone& nominal : nominal_zones)
        append(other_zones, nominal.islands);
    if (other_zones.empty())
        return taken;

    // The part of it this row covers now and did not own on the previous layer.
    const ExPolygons& own_previous_masks = previous_rows[row_idx].masks;
    taken.all                            = own_previous_masks.empty() ? row_masks : diff_ex(row_masks, own_previous_masks);
    if (!taken.all.empty())
        taken.all = intersection_ex(other_zones, taken.all);
    taken.growth = float(scale_(LOCAL_Z_PERIMETER_MASK_EXPAND_MM));
    if (!taken.all.empty())
        taken.masks = opening_ex(taken.all, taken.growth);
    return taken;
}

// The strips that one zone, which continues beside them, gives up to a resuming row: steps of the zone's edge.
struct LocalZZoneSteps
{
    // Top of what the zone printed there on the previous layer.
    double     owner_top{0.};
    ExPolygons strips;
};

// The tip of a zone that a row has taken over and has not printed a pass over yet. z: the top of the tip.
struct LocalZPendingTip
{
    ExPolygons masks;
    double     z{0.};
};

static std::vector<LocalZZoneSteps> local_z_zone_steps_under_resuming_row(const LocalZTakenOverArea&                        taken,
                                                                          const size_t                                      row_idx,
                                                                          const std::vector<LocalZIndependentRowFootprint>& previous_rows,
                                                                          const double                                      row_z_cursor,
                                                                          const LocalZNominalZones& previous_nominal_zones,
                                                                          const double              previous_layer_top)
{
    std::vector<LocalZZoneSteps> steps;
    if (taken.empty())
        return steps;
    const auto collect = [&taken, &steps](const double owner_top, const ExPolygons& islands) {
        LocalZZoneSteps zone_steps;
        zone_steps.owner_top = owner_top;
        for (const ExPolygon& island : islands) {
            bool ends = false;
            if (taken.under(island, ends).empty() || ends)
                continue;
            // All of what changes hands along this island, with the parts narrower than a wall.
            append(zone_steps.strips, intersection_ex(ExPolygons{island}, taken.all));
        }
        if (!zone_steps.strips.empty())
            steps.emplace_back(std::move(zone_steps));
    };
    for (size_t other_idx = 0; other_idx < previous_rows.size(); ++other_idx) {
        const LocalZIndependentRowFootprint& other = previous_rows[other_idx];
        if (other_idx == row_idx)
            continue;
        if (other.top > row_z_cursor + EPSILON)
            collect(other.top, other.open_masks());
        collect(previous_layer_top, other.closed);
    }
    for (const LocalZNominalZone& nominal : previous_nominal_zones)
        collect(previous_layer_top, nominal.islands);
    return steps;
}

// Where a lagging row covers a colour zone that ended on the previous layer, its next pass starts at row_z_cursor,
// below what that zone has already printed there. The pass above keeps its height and its shape; the last layer of
// the zone is cut down to row_z_cursor as a whole:
// - what lies above row_z_cursor is not printed: the pass above occupies that space,
// - the pass or nominal layer that straddles row_z_cursor is printed there as a shorter one, a nominal layer as a
//   pass of its own filament. A cut thinner than half that nozzle's minimum height is omitted.
// A zone that continues and only gives up a step of its edge is left alone: there the row's pass stops short of
// the step instead, see SubLayerPlan::held_back_masks.
//
// plans and intervals hold the layers below the current one and are updated in place.
static void cut_local_z_zones_under_resuming_row(std::vector<SubLayerPlan>&             plans,
                                                 std::vector<LocalZInterval>&           intervals,
                                                 const LocalZTakenOverArea&             taken,
                                                 size_t                                 row_count,
                                                 double                                 row_z_cursor,
                                                 const std::vector<double>&             nozzle_min_layer_heights,
                                                 const std::vector<LocalZNominalZones>& nominal_zones)
{
    // Whether an island of a pass or nominal zone ends under the row.
    const auto island_ends = [&taken](const ExPolygon& island) {
        bool ends = false;
        taken.under(island, ends);
        return ends;
    };

    const size_t             num_physical = nozzle_min_layer_heights.size();
    const LocalZNominalZones no_zones;
    // Nominal zones cut down to a pass share the dependency group of the fixed-colour passes.
    const size_t nominal_group = row_count + 1;
    for (size_t layer_idx = intervals.size(); layer_idx-- > 0;) {
        LocalZInterval& interval = intervals[layer_idx];
        if (!interval.independent_layer_height || interval.z_hi <= row_z_cursor + EPSILON)
            break;

        const size_t              first_idx = interval.first_sublayer_idx;
        size_t                    end_idx   = std::min(plans.size(), first_idx + interval.sublayer_count);
        const size_t              old_count = end_idx - first_idx;
        std::vector<SubLayerPlan> cut_plans;
        bool                      layer_changed = false;

        // Passes of the other rows. Of the row's own passes, only those that closed one of its islands on an
        // earlier layer reach above its cursor.
        for (size_t plan_idx = first_idx; plan_idx < end_idx;) {
            SubLayerPlan& plan     = plans[plan_idx];
            const auto    masks_it = std::find_if(plan.painted_masks_by_extruder.begin(), plan.painted_masks_by_extruder.end(),
                                                  [](const ExPolygons& masks) { return !masks.empty(); });
            if (!plan.split_interval || plan.dependency_group == 0 || plan.dependency_group > row_count ||
                plan.print_z <= row_z_cursor + EPSILON || masks_it == plan.painted_masks_by_extruder.end()) {
                ++plan_idx;
                continue;
            }

            ExPolygons kept_zones;
            ExPolygons cut_zones;
            for (const ExPolygon& zone : *masks_it)
                (island_ends(zone) ? cut_zones : kept_zones).emplace_back(zone);
            if (cut_zones.empty()) {
                ++plan_idx;
                continue;
            }

            layer_changed             = true;
            const double plan_z_lo    = plan.print_z - plan.flow_height;
            const size_t extruder_idx = size_t(masks_it - plan.painted_masks_by_extruder.begin());
            if (row_z_cursor - plan_z_lo >= 0.5 * nozzle_min_layer_heights[extruder_idx]) {
                // Same dependency order as the pass it is cut from: passes of one order are chained by print_z.
                SubLayerPlan cut = plan;
                cut.z_hi         = row_z_cursor;
                cut.print_z      = row_z_cursor;
                cut.flow_height  = row_z_cursor - plan_z_lo;
                cut.held_back_masks.clear();
                cut.painted_masks_by_extruder[extruder_idx] = std::move(cut_zones);
                cut_plans.emplace_back(std::move(cut));
            }
            if (kept_zones.empty()) {
                plans.erase(plans.begin() + plan_idx);
                --end_idx;
            } else {
                *masks_it = std::move(kept_zones);
                ++plan_idx;
            }
        }

        // Zones printed at the nominal layer height. A pass printed in their place takes its area out of the
        // ordinary layer; what is added to the managed masks without such a pass is left out of this layer.
        const auto& layer_zones = nominal_zones.empty() ? no_zones : nominal_zones[layer_idx];
        for (const LocalZNominalZone& nominal : layer_zones) {
            if (nominal.filament == 0 || nominal.filament > num_physical)
                continue;
            ExPolygons cut_zones;
            for (const ExPolygon& zone : nominal.islands)
                if (island_ends(zone))
                    cut_zones.emplace_back(zone);
            if (cut_zones.empty())
                continue;
            // The ordinary layer gives way exactly where the walls of the cut pass begin. Its masks are grown less
            // than a pass mask, so without this a wall running along the cut would be printed by both.
            append(interval.managed_masks,
                   offset_ex(cut_zones, float(scale_(LOCAL_Z_PERIMETER_MASK_EXPAND_MM - LOCAL_Z_BASE_MASK_EXPAND_MM))));
            if (row_z_cursor - interval.z_lo < 0.5 * nozzle_min_layer_heights[nominal.filament - 1])
                continue;

            layer_changed = true;
            SubLayerPlan cut;
            cut.layer_id         = interval.layer_id;
            cut.split_interval   = true;
            cut.z_lo             = interval.z_lo;
            cut.z_hi             = row_z_cursor;
            cut.print_z          = row_z_cursor;
            cut.flow_height      = row_z_cursor - interval.z_lo;
            cut.dependency_group = nominal_group;
            cut.dependency_order = nominal.filament - 1;
            cut.painted_masks_by_extruder.assign(num_physical, ExPolygons());
            cut.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
            cut.painted_masks_by_extruder[nominal.filament - 1] = std::move(cut_zones);
            cut_plans.emplace_back(std::move(cut));
        }
        if (!layer_changed)
            continue;

        for (SubLayerPlan& cut : cut_plans) {
            interval.sublayer_height = std::min(interval.sublayer_height, cut.flow_height);
            plans.insert(plans.begin() + end_idx, std::move(cut));
            ++end_idx;
        }
        std::sort(plans.begin() + first_idx, plans.begin() + end_idx, independent_local_z_pass_less);
        for (size_t plan_idx = first_idx; plan_idx < end_idx; ++plan_idx)
            plans[plan_idx].pass_index = plan_idx - first_idx;

        const size_t new_count  = end_idx - first_idx;
        interval.sublayer_count = new_count;
        for (size_t later_idx = layer_idx + 1; later_idx < intervals.size(); ++later_idx)
            intervals[later_idx].first_sublayer_idx = intervals[later_idx].first_sublayer_idx + new_count - old_count;
    }
}

// Flat model faces between two slice planes can terminate part of a connected recipe
// (a shelf or a new part above it). A taper or a moving paint boundary has no such face.
static std::vector<Polygons> local_z_horizontal_interfaces(const PrintObject& object, const std::function<void()>& throw_on_cancel)
{
    std::vector<double> planes;
    for (const Layer* layer : object.layers())
        planes.push_back(layer->slice_z);
    std::vector<Polygons> interfaces(planes.size());
    for (const ModelVolume* volume : object.model_object()->volumes) {
        if (!volume->is_model_part() && !volume->is_negative_volume() && !volume->is_modifier())
            continue;
        const Transform3d transform = object.trafo_centered() * volume->get_matrix();
        const auto&       mesh      = volume->mesh().its;
        for (size_t i = 0; i < mesh.indices.size(); ++i) {
            if (i % 4096 == 0)
                throw_on_cancel();
            const auto& indices = mesh.indices[i];
            const auto  vertex  = [&](int n) -> Vec3d { return transform * mesh.vertices[indices[n]].cast<double>(); };
            const Vec3d a = vertex(0), b = vertex(1);
            if (std::abs(a.z() - b.z()) > EPSILON || a.z() < planes.front() - EPSILON || a.z() > planes.back() + EPSILON)
                continue;
            const Vec3d c = vertex(2);
            if (std::abs(a.z() - c.z()) > EPSILON)
                continue;
            const auto   upper = std::lower_bound(planes.begin(), planes.end(), a.z() - EPSILON);
            const size_t layer = size_t(upper - planes.begin());
            Polygon      face({Point::new_scale(a), Point::new_scale(b), Point::new_scale(c)});
            face.make_counter_clockwise();
            if (layer > 0)
                interfaces[layer - 1].push_back(face);
            if (upper != planes.end() && std::abs(*upper - a.z()) <= EPSILON)
                interfaces[layer].push_back(std::move(face));
        }
    }
    return interfaces;
}

static void build_local_z_plan(PrintObject&                                print_object,
                               const std::vector<std::vector<ExPolygons>>& segmentation,
                               const std::vector<LocalZNominalZones>&      nominal_zones,
                               bool                                        whole_object_scope_active,
                               const std::function<void()>&                throw_on_cancel,
                               bool&                                       height_limits_violated)
{
    print_object.clear_local_z_plan();

    const Print*      print       = print_object.print();
    const std::string object_name = print_object.model_object() ? print_object.model_object()->name : std::string("<unknown>");
    if (print == nullptr || print_object.layer_count() == 0 || segmentation.size() != print_object.layer_count()) {
        BOOST_LOG_TRIVIAL(debug) << "Local-Z plan skipped: invalid preconditions"
                                 << " object=" << object_name << " print_ptr=" << (print != nullptr)
                                 << " layer_count=" << print_object.layer_count() << " segmentation_layers=" << segmentation.size();
        return;
    }

    const PrintConfig& print_cfg = print->config();
    const auto         settings  = resolve_local_z_settings(*print, whole_object_scope_active);

    const size_t num_physical = print_cfg.filament_colour.size();
    if (num_physical == 0) {
        BOOST_LOG_TRIVIAL(warning) << "Local-Z plan skipped: no physical filaments"
                                   << " object=" << object_name;
        return;
    }

    std::vector<double> nozzle_min_layer_heights(num_physical), nozzle_max_layer_heights(num_physical);
    for (size_t i = 0; i < num_physical; ++i) {
        nozzle_min_layer_heights[i] = Slicing::min_layer_height_from_nozzle(print_cfg, int(i + 1));
        nozzle_max_layer_heights[i] = Slicing::max_layer_height_from_nozzle(print_cfg, int(i + 1));
    }

    const MixedFilamentManager& mixed_mgr = print->mixed_filament_manager();
    auto                        rows      = prepare_local_z_rows(*print, settings);
    const auto enabled_row_count = std::count_if(rows.begin(), rows.end(), [](const LocalZRow& row) { return row.uses_local_z != 0; });
    if (enabled_row_count == 0)
        return;

    BOOST_LOG_TRIVIAL(debug) << "Local-Z plan start"
                             << " object=" << object_name << " layers=" << print_object.layer_count() << " nozzle_height_limits=1"
                             << " preferred_a=" << settings.preferred_a << " preferred_b=" << settings.preferred_b
                             << " gradient_nominal_height=" << settings.gradient_nominal_height
                             << " direct_multicolor=" << (settings.local_z_direct_multicolor ? 1 : 0)
                             << " independent_layer_height=" << (settings.local_z_independent_layer_height ? 1 : 0)
                             << " global_mode=" << (settings.local_z_mode ? 1 : 0) << " enabled_rows=" << enabled_row_count
                             << " full_domain=" << (settings.local_z_whole_objects ? 1 : 0)
                             << " preserve_first_layer=" << (settings.local_z_preserve_first_layer ? 1 : 0)
                             << " gradient_middle_filament_window=" << (100.0 * settings.gradient_middle_window_fraction)
                             << " physical_filaments=" << num_physical;

    std::vector<LocalZInterval> intervals;
    std::vector<SubLayerPlan>   plans;
    intervals.reserve(print_object.layer_count());
    size_t mixed_intervals                       = 0;
    size_t split_intervals                       = 0;
    size_t non_split_mixed_intervals             = 0;
    size_t total_generated_sublayer_cnt          = 0;
    size_t total_mixed_state_layers              = 0;
    size_t forced_height_resolve_calls           = 0;
    size_t forced_height_resolve_invalid_target  = 0;
    size_t split_passes_total                    = 0;
    size_t split_passes_with_painted_masks       = 0;
    size_t split_intervals_without_painted_masks = 0;
    size_t strict_ab_assignments                 = 0;
    size_t alternating_height_intervals          = 0;

    // Keep local-Z cadence isolated per mixed row so independent painted zones
    // do not influence each other when resolving fallback cadence.
    // Multi-color layer-cycle rows choose a pair once per nominal layer/zone
    // and rotate that pair independently from per-subpass A/B cadence.
    // Painted-only Local-Z keeps cadence isolated per zone. Whole-object Local-Z
    // instead syncs newly introduced painted rows to the dominant mixed cadence
    // so painted islands do not restart their phase at the boundary.

    // What every independent row printed on the previous layer. Empty after a layer that is not independent.
    std::vector<LocalZIndependentRowFootprint> previous_row_footprints(rows.size());
    // The zone tips every independent row has taken over and not printed a pass over yet. Its next pass starts
    // below their tops, so it stops short of them.
    std::vector<std::vector<LocalZPendingTip>> row_pending_tips(rows.size());

    std::vector<uint8_t> independent_layers(segmentation.size(), uint8_t(0));
    for (size_t scan_layer = 0; scan_layer < segmentation.size(); ++scan_layer) {
        std::vector<uint8_t> row_active_scan(rows.size(), uint8_t(0));
        for (size_t channel_idx = 0; channel_idx < segmentation[scan_layer].size(); ++channel_idx) {
            if (segmentation[scan_layer][channel_idx].empty())
                continue;
            const unsigned int state_id = segmentation_channel_filament_id(channel_idx);
            if (!mixed_mgr.is_mixed(state_id, num_physical))
                continue;
            const int mixed_idx = mixed_mgr.mixed_index_from_filament_id(state_id, num_physical);
            if (mixed_idx < 0 || size_t(mixed_idx) >= rows.size())
                continue;
            if (rows[size_t(mixed_idx)].uses_local_z == 0)
                continue;
            row_active_scan[size_t(mixed_idx)] = uint8_t(1);
        }
        bool any_active           = false;
        bool independent_eligible = true;
        for (size_t row_idx = 0; row_idx < row_active_scan.size(); ++row_idx) {
            if (row_active_scan[row_idx] == 0)
                continue;
            any_active           = true;
            independent_eligible = independent_eligible && (rows[row_idx].is_gradient != 0 || (settings.local_z_independent_layer_height &&
                                                                                               !rows[row_idx].direct_cadence.empty()));
        }
        independent_layers[scan_layer] = any_active && independent_eligible &&
                                         mixed_filament_local_z_should_subdivide_layer(scan_layer, settings.local_z_whole_objects,
                                                                                       settings.local_z_preserve_first_layer);
        for (size_t row_idx = 0; row_idx < rows.size(); ++row_idx) {
            if (rows[row_idx].is_gradient == 0 || row_active_scan[row_idx] == 0)
                continue;
            rows[row_idx].gradient_layers.push_back(int(scan_layer));
        }
    }

    for (size_t row_idx = 0; row_idx < rows.size(); ++row_idx) {
        if (rows[row_idx].is_gradient == 0)
            continue;
        rows[row_idx].gradient_layers = local_z_continuous_layer_range(std::move(rows[row_idx].gradient_layers));
    }

    for (size_t row_idx = 0; row_idx < rows.size(); ++row_idx) {
        const std::vector<int>& gradient_layers = rows[row_idx].gradient_layers;
        if (gradient_layers.empty())
            continue;
        const Layer* first_layer = print_object.get_layer(gradient_layers.front());
        const Layer* last_layer  = print_object.get_layer(gradient_layers.back());
        if (first_layer == nullptr || last_layer == nullptr)
            continue;
        rows[row_idx].gradient_bounds = {first_layer->print_z - first_layer->height, last_layer->print_z};
    }

    auto gradient_progress_for_definition = [&](size_t row_idx, size_t layer_id) -> std::optional<double> {
        if (row_idx >= rows.size() || rows[row_idx].is_gradient == 0)
            return std::nullopt;
        const auto& layers = rows[row_idx].gradient_layers;
        if (layers.empty())
            return std::nullopt;

        const int li = int(layer_id);
        if (li < layers.front() || li > layers.back())
            return std::nullopt;

        const int idx   = li - layers.front();
        const int count = layers.back() - layers.front() + 1;
        return count > 0 ? std::optional<double>((2.0 * double(idx) + 1.0) / (2.0 * double(count))) : std::optional<double>(0.5);
    };

    auto gradient_progress_step_for_definition = [&](size_t row_idx) -> double {
        if (row_idx >= rows.size() || rows[row_idx].is_gradient == 0)
            return 1.0;
        const auto& layers = rows[row_idx].gradient_layers;
        if (layers.empty())
            return 1.0;

        const int count = layers.back() - layers.front() + 1;
        return count > 0 ? 1.0 / double(count) : 1.0;
    };

    auto effective_gradient_active_pair_for_definition = [&](size_t row_idx, size_t layer_id, LocalZActivePair& pair_out) -> bool {
        if (row_idx >= rows.size())
            return false;

        const std::vector<unsigned int>& ids            = rows[row_idx].gradient_components;
        const std::optional<double>      progress       = gradient_progress_for_definition(row_idx, layer_id);
        const auto&                      stop_positions = rows[row_idx].gradient_stops;
        if (!progress)
            return false;

        if (!local_z_gradient_active_pair_for_progress(ids, stop_positions, *progress, settings.gradient_middle_window_fraction, pair_out,
                                                       rows[row_idx].definition.gradient_solid_widths))
            return false;
        local_z_orient_pair_to_follow_previous(pair_out, rows[row_idx].state.last_gradient_extruder);
        return pair_out.valid_pair(num_physical);
    };

    auto effective_gradient_heights_for_definition = [&](size_t row_idx, size_t layer_id, double base_height, double& h_a_out,
                                                         double& h_b_out) -> bool {
        if (row_idx >= rows.size() || rows[row_idx].is_gradient == 0 || base_height <= EPSILON)
            return false;

        LocalZActivePair active_pair;
        if (effective_gradient_active_pair_for_definition(row_idx, layer_id, active_pair)) {
            const double r_a = std::clamp(1.0 - double(active_pair.mix_b_percent) / 100.0, 0.01, 0.99);
            h_a_out          = r_a * base_height;
            h_b_out          = (1.0 - r_a) * base_height;
            return true;
        }

        const std::optional<double> progress = gradient_progress_for_definition(row_idx, layer_id);
        if (!progress)
            return false;

        const MixedFilament& gradient = rows[row_idx].definition;
        double r_a = double(gradient.gradient_start) + (double(gradient.gradient_end) - double(gradient.gradient_start)) * *progress;
        r_a        = std::clamp(r_a, 0.01, 0.99);
        h_a_out    = r_a * base_height;
        h_b_out    = (1.0 - r_a) * base_height;
        return true;
    };

    auto build_direct_pass_heights_for_definition = [&](size_t row_idx, size_t layer_id, double base_height) -> std::vector<double> {
        if (row_idx >= rows.size())
            return {};

        (void) layer_id;
        return build_local_z_direct_multicolor_pass_heights(rows[row_idx].definition, rows[row_idx].direct_weights, base_height,
                                                            rows[row_idx].min_sublayer_height, rows[row_idx].direct_components.size());
    };

    auto build_direct_sequence_for_definition = [&](size_t row_idx, size_t layer_id,
                                                    const std::vector<double>& pass_heights) -> std::vector<unsigned int> {
        if (row_idx >= rows.size() || pass_heights.empty())
            return {};

        (void) layer_id;
        return build_local_z_direct_multicolor_sequence(rows[row_idx].direct_components, rows[row_idx].direct_weights, pass_heights,
                                                        rows[row_idx].state.component_error);
    };

    size_t channel_count = 0;
    for (const auto& channels : segmentation)
        channel_count = std::max(channel_count, channels.size());
    const std::vector<int> mixed_rows = mixed_filament_channel_rows(mixed_mgr, num_physical, channel_count);

    // Keep cadence through moving paint boundaries. Only a physical ledge, or an entire
    // island losing this recipe, needs a terminal pass at the nominal plane.
    //
    // The islands of a row that end on a layer, with nothing of the row above them. They are closed at the top of
    // that layer on their own, while the rest of the row keeps its cadence. No value: the whole row is closed there,
    // because nothing of it continues, a ledge cuts into an island that does, or the row spans several zones.
    //
    // A flat face is a ledge only where the row gives up a strip at least as wide as the narrowest nozzle under
    // it. A finely tessellated organic surface has horizontal triangles a few hundredths of a millimetre across
    // on most layers. They are no shelf that could be printed flat, and closing the whole row for them would
    // stretch its passes on every such layer.
    double narrowest_nozzle = std::numeric_limits<double>::max();
    for (size_t i = 0; i < num_physical; ++i)
        narrowest_nozzle = std::min(narrowest_nozzle, print_cfg.nozzle_diameter.get_at(i));
    const float min_ledge_half_width = float(scale_(0.5 * narrowest_nozzle));

    std::optional<std::vector<Polygons>>                           horizontal_interfaces;
    std::map<std::pair<size_t, size_t>, std::optional<ExPolygons>> row_endings;
    auto row_ending_islands = [&](size_t row, size_t layer) -> const std::optional<ExPolygons>& {
        throw_on_cancel();
        const auto key = std::make_pair(row, layer);
        if (const auto found = row_endings.find(key); found != row_endings.end())
            return found->second;

        std::optional<ExPolygons>& ending = row_endings[key];
        const auto&                here   = segmentation[layer];
        const auto&                above  = segmentation[layer + 1];
        size_t                     zones  = 0;
        for (size_t c = 0; c < here.size(); ++c)
            if (mixed_rows[c] == int(row) && !here[c].empty())
                ++zones;
        const bool by_island = zones == 1;
        ExPolygons ended;
        bool       continues = zones == 0;
        for (size_t c = 0; c < here.size(); ++c) {
            if (mixed_rows[c] != int(row) || here[c].empty())
                continue;
            if (c >= above.size() || above[c].empty())
                return ending;
            if (here[c] == above[c]) {
                continues = true;
                continue;
            }

            if (!horizontal_interfaces)
                horizontal_interfaces = local_z_horizontal_interfaces(print_object, throw_on_cancel);
            const Polygons& faces  = (*horizontal_interfaces)[layer];
            ExPolygons      ledges = faces.empty() ? ExPolygons() : intersection_ex(diff_ex(here[c], above[c]), faces);
            if (!ledges.empty())
                ledges = opening_ex(ledges, min_ledge_half_width);
            if (!by_island && !ledges.empty())
                return ending;

            for (const ExPolygon& island : here[c])
                if (!local_z_island_overlaps(above[c], island)) {
                    if (!by_island)
                        return ending;
                    ended.emplace_back(island);
                } else if (!ledges.empty() && !intersection_ex(ledges, island).empty())
                    return ending;
                else
                    continues = true;
        }
        if (continues)
            ending = std::move(ended);
        return ending;
    };
    auto row_continues_above = [&](size_t row, size_t layer) { return row_ending_islands(row, layer).has_value(); };

    // Only immutable geometry is prepared in parallel. Cadence, gradient state,
    // error accumulation, dependency IDs and plan emission remain ordered below.
    // Limit retained work by both layers and input vertices. An oversized single
    // layer must still run; the input budget is not a hard output-memory bound.
    constexpr size_t                     batch_layer_limit = 64, batch_point_limit = 131072;
    std::vector<PreparedLocalZGeometry>  prepared_batch;
    std::vector<std::vector<ExPolygons>> batch_fixed_masks;
    size_t                               batch_begin = 0, batch_end = 0, fixed_begin = 0;
    const std::vector<ExPolygons>        no_fixed_masks(num_physical);
    for (size_t layer_id = 0; layer_id < print_object.layer_count(); ++layer_id) {
        throw_on_cancel();
        if (layer_id == batch_end) {
            prepared_batch.clear();
            batch_fixed_masks.clear();
            const LayerGeometryBatch batch = next_layer_geometry_batch(layer_id, segmentation.size(), batch_layer_limit, batch_point_limit,
                                                                       [&](size_t i) {
                                                                           size_t points = 0;
                                                                           for (const ExPolygons& masks : segmentation[i])
                                                                               points += count_points(masks);
                                                                           for (const LayerRegion* region :
                                                                                print_object.get_layer(int(i))->regions())
                                                                               for (const Surface& surface : region->slices.surfaces)
                                                                                   points += count_points(surface.expolygon);
                                                                           return points;
                                                                       });
            batch_begin                    = batch.begin;
            batch_end                      = batch.end;
            // Neighbor halos are immutable and shared by all consumers in this
            // batch. Two small halo recomputations avoid cross-batch ownership.
            fixed_begin            = batch.neighbor_begin;
            const size_t fixed_end = batch.neighbor_end;
            batch_fixed_masks.resize(fixed_end - fixed_begin);
            tbb::parallel_for(tbb::blocked_range<size_t>(fixed_begin, fixed_end, 1), [&](const tbb::blocked_range<size_t>& range) {
                for (size_t i = range.begin(); i < range.end(); ++i) {
                    throw_on_cancel();
                    batch_fixed_masks[i - fixed_begin] = collect_local_z_fixed_state_masks_by_extruder(segmentation[i], num_physical);
                }
            });
            prepared_batch.resize(batch_end - batch_begin);
            tbb::parallel_for(tbb::blocked_range<size_t>(batch_begin, batch_end, 1), [&](const tbb::blocked_range<size_t>& range) {
                for (size_t i = range.begin(); i < range.end(); ++i) {
                    throw_on_cancel();
                    prepared_batch[i - batch_begin] = prepare_local_z_geometry(segmentation, rows, mixed_rows, num_physical,
                                                                               settings.local_z_whole_objects, i,
                                                                               batch_fixed_masks[i - fixed_begin]);
                }
            });
        }
        PreparedLocalZGeometry prepared = std::move(prepared_batch[layer_id - batch_begin]);
        const Layer&   layer = *print_object.get_layer(int(layer_id));
        LocalZInterval interval;
        interval.layer_id               = size_t(layer.id());
        interval.z_lo                   = layer.print_z - layer.height;
        interval.z_hi                   = layer.print_z;
        interval.base_height            = layer.height;
        interval.sublayer_height        = layer.height;
        interval.first_sublayer_idx     = plans.size();
        const bool subdivide_this_layer = mixed_filament_local_z_should_subdivide_layer(layer_id, settings.local_z_whole_objects,
                                                                                        settings.local_z_preserve_first_layer);

        interval.has_mixed_paint              = prepared.has_mixed_paint;
        auto&        mixed_masks              = prepared.mixed_masks;
        auto&        row_state_masks          = prepared.row_masks;
        auto&        row_state_ids            = prepared.row_ids;
        auto&        fixed_state_masks_union  = prepared.fixed_union;
        const auto&  row_active_this_layer    = prepared.row_active;
        double       shared_min_sublayer_height = 0.01;
        for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx)
            if (row_active_this_layer[row_idx])
                shared_min_sublayer_height = std::max(shared_min_sublayer_height, rows[row_idx].min_sublayer_height);
        const size_t dominant_mixed_idx       = prepared.dominant_mixed_idx;
        const size_t mixed_state_count        = prepared.mixed_state_count;
        const size_t active_mixed_definitions = size_t(std::count(row_active_this_layer.begin(), row_active_this_layer.end(), uint8_t(1)));
        double       dominant_gradient_h_a = 0.0, dominant_gradient_h_b = 0.0;
        bool         dominant_gradient_valid = false, dominant_is_gradient = false;
        for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
            if (row_active_this_layer[row_idx] == 0) {
                if (row_idx < rows.size())
                    rows[row_idx].state.last_gradient_extruder = 0;
                continue;
            }
            if (row_active_this_layer[row_idx] != 0 && rows[row_idx].state.was_active == 0) {
                if (row_idx < rows.size())
                    rows[row_idx].state.last_gradient_extruder = 0;
                if (rows[row_idx].uses_direct_solver != 0 &&
                    rows[row_idx].state.component_error.size() == rows[row_idx].direct_components.size()) {
                    std::fill(rows[row_idx].state.component_error.begin(), rows[row_idx].state.component_error.end(), 0.0);
                }
                const bool can_sync_to_dominant = settings.local_z_whole_objects && dominant_mixed_idx < rows.size() &&
                                                  dominant_mixed_idx != row_idx && row_active_this_layer[dominant_mixed_idx] != 0;
                if (can_sync_to_dominant) {
                    rows[row_idx].state.cadence_index    = rows[dominant_mixed_idx].state.cadence_index;
                    rows[row_idx].state.pair_cycle_index = rows[dominant_mixed_idx].state.pair_cycle_index;
                } else {
                    rows[row_idx].state.cadence_index    = 0;
                    rows[row_idx].state.pair_cycle_index = 0;
                }
            }
        }
        std::vector<LocalZActivePair> row_active_pairs(rows.size());
        for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
            if (row_active_this_layer[row_idx] == 0 || !local_z_eligible_mixed_definition(rows[row_idx].definition))
                continue;
            if (rows[row_idx].uses_direct_solver != 0)
                continue;

            LocalZActivePair gradient_pair;
            if (effective_gradient_active_pair_for_definition(row_idx, layer_id, gradient_pair)) {
                row_active_pairs[row_idx] = gradient_pair;
                continue;
            }

            const int cadence_index   = rows[row_idx].uses_pair_cycle != 0 ? rows[row_idx].state.pair_cycle_index :
                                                                             rows[row_idx].state.cadence_index;
            row_active_pairs[row_idx] = derive_local_z_active_pair(rows[row_idx].definition, rows[row_idx].pair_cycle, num_physical,
                                                                   cadence_index);
        }
        if (dominant_mixed_idx < rows.size()) {
            const LocalZActivePair& dominant_pair          = row_active_pairs[dominant_mixed_idx];
            const int               dominant_mix_b_percent = dominant_pair.valid_pair(num_physical) ? dominant_pair.mix_b_percent :
                                                                                                      rows[dominant_mixed_idx].definition.mix_b_percent;
            if (rows[dominant_mixed_idx].uses_direct_solver == 0) {
                dominant_is_gradient = effective_gradient_heights_for_definition(dominant_mixed_idx, layer_id, interval.base_height,
                                                                                 dominant_gradient_h_a, dominant_gradient_h_b);
                if (!dominant_is_gradient)
                    compute_local_z_component_heights(dominant_mix_b_percent, interval.base_height, shared_min_sublayer_height,
                                                      dominant_gradient_h_a, dominant_gradient_h_b);
                dominant_gradient_valid = true;
            }
        }
        total_mixed_state_layers += prepared.mixed_state_count;
        if (interval.has_mixed_paint)
            ++mixed_intervals;
        const auto& fixed_state_masks_by_extruder      = batch_fixed_masks[layer_id - fixed_begin];
        const auto& prev_fixed_state_masks_by_extruder = layer_id == 0 ? no_fixed_masks : batch_fixed_masks[layer_id - 1 - fixed_begin];
        const auto& next_fixed_state_masks_by_extruder = layer_id + 1 == segmentation.size() ? no_fixed_masks :
                                                                                               batch_fixed_masks[layer_id + 1 - fixed_begin];
        size_t           active_row_mask_components = 0;
        size_t           active_row_mask_vertices   = 0;
        for (size_t row_idx = 0; row_idx < row_state_masks.size(); ++row_idx)
            if (row_active_this_layer[row_idx] != 0) {
                active_row_mask_components += row_state_masks[row_idx].size();
                for (const ExPolygon& expoly : row_state_masks[row_idx]) {
                    active_row_mask_vertices += expoly.contour.points.size();
                    for (const Polygon& hole : expoly.holes)
                        active_row_mask_vertices += hole.points.size();
                }
            }

        const bool independent_interval = interval.has_mixed_paint && independent_layers[layer_id] != 0;

        if (independent_interval) {
            interval.independent_layer_height = true;
            interval.managed_masks            = mixed_masks;
            ++split_intervals;

            std::vector<SubLayerPlan> independent_plans;
            independent_plans.reserve(std::max<size_t>(2, active_mixed_definitions * 2));
            std::vector<LocalZIndependentRowFootprint> row_footprints(rows.size());
            // Where every row resumed on this layer, and how far below the layer bottom that is. -1: the row does
            // not run a stack of its own here.
            std::vector<double> row_resume_z(rows.size(), 0.);
            std::vector<double> row_lag(rows.size(), -1.);
            // The first pass of every row on this layer, as an index into independent_plans, and the first pass over
            // the islands that are closed here if that is a pass of its own. -1: none.
            std::vector<size_t> row_first_plan(rows.size(), size_t(-1)), row_first_closing_plan(rows.size(), size_t(-1));
            for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
                if (row_active_this_layer[row_idx] == 0 || row_state_masks[row_idx].empty())
                    continue;

                IndependentCadenceState&                        state          = rows[row_idx].state.independent;
                const bool                                      gradient_row   = row_idx < rows.size() && rows[row_idx].is_gradient != 0;
                const std::vector<LocalZIndependentDirectPass>& direct_cadence = rows[row_idx].direct_cadence;
                if (!state.active || rows[row_idx].state.was_active == 0 || state.z_cursor > interval.z_hi + EPSILON) {
                    const bool continuing = layer_id > 0 && rows[row_idx].state.was_active && independent_layers[layer_id - 1] &&
                                            std::abs(state.z_cursor - interval.z_lo) < EPSILON;
                    if (continuing) {
                        state.gradient_cadence.clear();
                        state.gradient_pass_index = 0;
                    } else
                        state = IndependentCadenceState{};
                    state.active      = true;
                    state.z_cursor    = interval.z_lo;
                    size_t last_layer = layer_id;
                    while (last_layer + 1 < print_object.layer_count() && independent_layers[last_layer + 1] != 0 &&
                           row_continues_above(row_idx, last_layer))
                        ++last_layer;
                    state.z_end = print_object.get_layer(int(last_layer))->print_z;
                }

                row_resume_z[row_idx] = state.z_cursor;
                row_lag[row_idx]      = std::max(0., interval.z_lo - state.z_cursor);

                auto starts = local_z_island_starts(previous_row_footprints[row_idx], row_state_masks[row_idx], layer, state.z_cursor);

                // The islands that end on this layer while the row continues on others are closed at the top of
                // this layer. The others keep the cadence.
                ExPolygons closing_masks, open_masks;
                if (interval.z_hi < state.z_end - EPSILON)
                    if (const std::optional<ExPolygons>& ending = row_ending_islands(row_idx, layer_id); ending && !ending->empty())
                        for (const ExPolygon& island : row_state_masks[row_idx])
                            (intersection_ex(*ending, island).empty() ? open_masks : closing_masks).emplace_back(island);

                struct RowPass
                {
                    double       z_hi;
                    double       height;
                    unsigned int extruder_id;
                };
                // The passes of the row on this layer, and those of the islands that are closed here.
                std::vector<RowPass> row_passes, closing_passes;

                // Returns the index of the pass in independent_plans, or -1 if there is nothing to print.
                auto append_independent_pass = [&](const RowPass& pass, const ExPolygons& masks) {
                    if (pass.height <= EPSILON || pass.extruder_id == 0 || pass.extruder_id > num_physical || masks.empty())
                        return size_t(-1);

                    SubLayerPlan plan;
                    plan.layer_id         = interval.layer_id;
                    plan.pass_index       = independent_plans.size();
                    plan.split_interval   = true;
                    plan.z_lo             = pass.z_hi - pass.height;
                    plan.z_hi             = pass.z_hi;
                    plan.print_z          = pass.z_hi;
                    plan.flow_height      = pass.height;
                    plan.dependency_group = row_idx + 1;
                    plan.dependency_order = state.emitted_passes++;
                    plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    append(plan.painted_masks_by_extruder[pass.extruder_id - 1], masks);
                    independent_plans.emplace_back(std::move(plan));
                    ++split_passes_total;
                    ++split_passes_with_painted_masks;
                    ++forced_height_resolve_calls;
                    return independent_plans.size() - 1;
                };

                // A short first pass combined with the next one can exceed the nozzle maximum.
                // Emit each part on the nominal layer that contains its top.
                auto append_island_start = [&](const RowPass& pass, double bottom, const ExPolygons& masks) {
                    std::vector<LocalZIndependentDirectPass> parts;
                    append_local_z_independent_component_height(parts, pass.extruder_id, pass.z_hi - bottom, print_cfg);
                    for (const auto& part : parts) {
                        if (bottom + part.height > interval.z_hi + EPSILON)
                            break;
                        if (part.height < nozzle_min_layer_heights[part.extruder_id - 1] - EPSILON)
                            height_limits_violated = true;
                        bottom += part.height;
                        append_independent_pass({bottom, part.height, part.extruder_id}, masks);
                    }
                    return bottom;
                };

                // Start disconnected islands at their own bottom, then join the row at a common pass top.
                // If only a sliver fits, carry its height into the next pass on that island alone.
                auto append_row_pass = [&](const RowPass& pass, const ExPolygons& masks) {
                    if (starts.empty())
                        return append_independent_pass(pass, masks);

                    ExPolygons                   continuing;
                    std::map<double, ExPolygons> first_passes;
                    const double                 minimum = nozzle_min_layer_heights[pass.extruder_id - 1];
                    for (const ExPolygon& island : masks) {
                        const auto it = std::find_if(starts.begin(), starts.end(),
                                                     [&](const LocalZIslandStart& start) { return start.mask == island; });
                        if (it == starts.end()) {
                            continuing.emplace_back(island);
                            continue;
                        }
                        const double height = pass.z_hi - it->bottom;
                        if (height < minimum - EPSILON) {
                            const bool ends = pass.z_hi >= state.z_end - EPSILON ||
                                              (pass.z_hi >= interval.z_hi - EPSILON &&
                                               std::find(closing_masks.begin(), closing_masks.end(), island) != closing_masks.end());
                            if (!ends)
                                continue;
                        }
                        first_passes[it->bottom].emplace_back(std::move(it->mask));
                        starts.erase(it);
                    }
                    for (const auto& [bottom, first_masks] : first_passes)
                        append_island_start(pass, bottom, first_masks);
                    return append_independent_pass(pass, continuing);
                };

                auto current_cadence_pass = [&](IndependentCadenceState& stack) -> const LocalZIndependentDirectPass* {
                    if (!gradient_row)
                        return direct_cadence.empty() ? nullptr : &direct_cadence[stack.cadence_index % direct_cadence.size()];
                    if (stack.gradient_pass_index < stack.gradient_cadence.size())
                        return &stack.gradient_cadence[stack.gradient_pass_index];

                    const auto [domain_lo, domain_hi]    = rows[row_idx].gradient_bounds;
                    const double remaining_domain_height = stack.z_end - stack.z_cursor;
                    if (remaining_domain_height <= EPSILON)
                        return nullptr;

                    const double cycle_height = std::min<double>(settings.gradient_nominal_height, remaining_domain_height);
                    // Sample at the nominal cycle midpoint, then extend only the solid-zone
                    // component. Sampling does not depend on the extension it is deciding.
                    const double progress     = std::clamp((stack.z_cursor + 0.5 * cycle_height - domain_lo) / (domain_hi - domain_lo), 0.0,
                                                           1.0);
                    const auto   sample       = sample_mixed_gradient_local_z(rows[row_idx].definition, num_physical, progress,
                                                                              settings.gradient_middle_window_fraction,
                                                                              settings.gradient_nominal_height, nozzle_min_layer_heights,
                                                                              nozzle_max_layer_heights);
                    stack.gradient_cadence    = build_local_z_independent_gradient_cadence(sample, remaining_domain_height,
                                                                                           stack.last_extruder, print_cfg);
                    stack.gradient_pass_index = 0;
                    return stack.gradient_cadence.empty() ? nullptr : &stack.gradient_cadence.front();
                };

                auto plan_passes = [&](IndependentCadenceState& stack, std::vector<RowPass>& passes) -> std::optional<RowPass> {
                    while (stack.z_cursor < interval.z_hi - EPSILON) {
                        const LocalZIndependentDirectPass* cadence_pass = current_cadence_pass(stack);
                        if (cadence_pass == nullptr)
                            break;
                        const double remaining_height = stack.z_end - stack.z_cursor;
                        if (remaining_height <= EPSILON)
                            break;
                        // At a gradient cycle boundary the next sample may select another tool.
                        // Reserve enough height for that row; within a cadence use the actual next nozzle.
                        unsigned int next_extruder = 0;
                        if (!gradient_row)
                            next_extruder = direct_cadence[(stack.cadence_index + 1) % direct_cadence.size()].extruder_id;
                        else if (stack.gradient_pass_index + 1 < stack.gradient_cadence.size())
                            next_extruder = stack.gradient_cadence[stack.gradient_pass_index + 1].extruder_id;
                        const double next_minimum = next_extruder > 0 ? nozzle_min_layer_heights[next_extruder - 1] :
                                                                        rows[row_idx].min_sublayer_height;
                        const double pass_minimum = nozzle_min_layer_heights[cadence_pass->extruder_id - 1];
                        const double pass_maximum = nozzle_max_layer_heights[cadence_pass->extruder_id - 1];
                        double height = local_z_bounded_pass_height(cadence_pass->height, remaining_height, pass_minimum, pass_maximum,
                                                                    next_minimum);
                        if (height <= 0.0) {
                            // Only unusable nozzle limits are fatal. No pass height could ever satisfy them.
                            if (!std::isfinite(pass_minimum) || !std::isfinite(pass_maximum) || pass_minimum <= 0.0 ||
                                pass_maximum + EPSILON < pass_minimum)
                                throw SlicingError(
                                    L("Local-Z cannot fit the nozzle layer height limits into this mixed region. Check the nozzle minimum "
                                      "and maximum layer heights in the printer settings."));
                            // The remaining mixed height cannot be divided within the limits. Print it with this
                            // component alone instead of aborting the slice; the caller reports the lost color ratio.
                            height                 = std::min(remaining_height, pass_maximum);
                            height_limits_violated = true;
                        }
                        const double next_z = stack.z_cursor + height;
                        if (next_z > interval.z_hi + EPSILON)
                            return RowPass{next_z, height, cadence_pass->extruder_id};

                        passes.push_back({std::min(next_z, interval.z_hi), height, cadence_pass->extruder_id});
                        stack.z_cursor      = next_z;
                        stack.last_extruder = cadence_pass->extruder_id;
                        if (gradient_row)
                            ++stack.gradient_pass_index;
                        else
                            ++stack.cadence_index;
                    }
                    return std::nullopt;
                };

                // Finish disappearing islands at this layer top using their own copy of the pending cycle.
                // The remaining islands keep both their height and their next filament.
                if (!closing_masks.empty()) {
                    IndependentCadenceState closing = state;
                    closing.z_end                   = interval.z_hi;
                    plan_passes(closing, closing_passes);
                }
                const auto next_pass = plan_passes(state, row_passes);

                // Passes that both stacks have in common are printed over all islands at once.
                size_t shared = row_passes.size();
                if (!closing_masks.empty()) {
                    shared = 0;
                    while (shared < row_passes.size() && shared < closing_passes.size() &&
                           row_passes[shared].extruder_id == closing_passes[shared].extruder_id &&
                           std::abs(row_passes[shared].z_hi - closing_passes[shared].z_hi) < EPSILON &&
                           std::abs(row_passes[shared].height - closing_passes[shared].height) < EPSILON)
                        ++shared;
                }
                for (size_t i = 0; i < shared; ++i) {
                    const size_t plan_idx = append_row_pass(row_passes[i], row_state_masks[row_idx]);
                    if (row_first_plan[row_idx] == size_t(-1))
                        row_first_plan[row_idx] = plan_idx;
                }
                // The others in the order of their tops, which is the order they are printed in.
                std::vector<std::pair<RowPass, bool>> own_passes;
                for (size_t i = shared; i < row_passes.size(); ++i)
                    own_passes.emplace_back(row_passes[i], false);
                for (size_t i = shared; i < closing_passes.size(); ++i)
                    own_passes.emplace_back(closing_passes[i], true);
                std::stable_sort(own_passes.begin(), own_passes.end(),
                                 [](const auto& lhs, const auto& rhs) { return lhs.first.z_hi < rhs.first.z_hi; });
                for (const auto& [pass, closes] : own_passes) {
                    const size_t plan_idx = append_row_pass(pass, closes ? closing_masks : open_masks);
                    // With no pass in common, each stack starts with a pass of its own where the row resumed.
                    if (closes && shared > 0)
                        continue;
                    size_t& first = closes ? row_first_closing_plan[row_idx] : row_first_plan[row_idx];
                    if (first == size_t(-1))
                        first = plan_idx;
                }

                // The row is still waiting, but the first part of a split start may already be due.
                if (next_pass)
                    for (LocalZIslandStart& start : starts)
                        if (next_pass->z_hi - start.bottom > nozzle_max_layer_heights[next_pass->extruder_id - 1] + EPSILON)
                            start.bottom = append_island_start(*next_pass, start.bottom, ExPolygons{start.mask});

                if (interval.z_hi >= state.z_end - EPSILON)
                    state.active = false;

                row_footprints[row_idx] = {std::move(row_state_masks[row_idx]), state.z_cursor, std::move(closing_masks),
                                           std::move(open_masks), std::move(starts)};
            }

            // A row that resumes below this layer's bottom would be printed into whatever it covers now and did not
            // own before.
            //
            // Where that is the step a zone edge takes on this layer, nothing changes height: the zone keeps its
            // tip, and the row's next pass stops short of it, at the edge the zone had on the layer below. Its walls
            // are generated for the row's region without the tip, so they end in a seam there like the walls of the
            // passes underneath. The pass after it starts above the tip and covers it. That next pass is the first
            // one the row prints from here on, which may be on a later layer.
            if (layer_id > 0) {
                const LocalZInterval&    previous_interval = intervals.back();
                const LocalZNominalZones no_zones;
                const auto&              previous_zones = nominal_zones.empty() ? no_zones : nominal_zones[layer_id - 1];
                for (size_t row_idx = 0; row_idx < row_lag.size(); ++row_idx) {
                    std::vector<LocalZPendingTip>& pending_tips = row_pending_tips[row_idx];
                    if (row_lag[row_idx] < 0.) {
                        pending_tips.clear();
                        continue;
                    }
                    if (row_lag[row_idx] > EPSILON) {
                        const LocalZTakenOverArea taken = local_z_area_taken_over_by_resuming_row(previous_interval, row_idx,
                                                                                                  row_footprints[row_idx].masks,
                                                                                                  previous_row_footprints,
                                                                                                  row_resume_z[row_idx], previous_zones);
                        for (LocalZZoneSteps& steps :
                             local_z_zone_steps_under_resuming_row(taken, row_idx, previous_row_footprints, row_resume_z[row_idx],
                                                                   previous_zones, previous_interval.z_hi))
                            pending_tips.push_back({std::move(steps.strips), steps.owner_top});
                        if (!taken.empty())
                            cut_local_z_zones_under_resuming_row(plans, intervals, taken, rows.size(), row_resume_z[row_idx],
                                                                 nozzle_min_layer_heights, nominal_zones);
                    }
                    if (pending_tips.empty())
                        continue;

                    // The first pass of the row on this layer, if it has one. The islands that are closed on this
                    // layer may have a first pass of their own. Both start where the row resumed.
                    const size_t first_idx   = row_first_plan[row_idx];
                    const size_t closing_idx = row_first_closing_plan[row_idx];
                    if (first_idx == size_t(-1) && closing_idx == size_t(-1))
                        continue;
                    const SubLayerPlan& first_pass = independent_plans[first_idx != size_t(-1) ? first_idx : closing_idx];
                    const double        pass_z_lo  = first_pass.print_z - first_pass.flow_height;
                    ExPolygons          held_back;
                    for (const LocalZPendingTip& tip : pending_tips)
                        if (tip.z > pass_z_lo + EPSILON)
                            append(held_back, intersection_ex(tip.masks, row_footprints[row_idx].masks));
                    // Without a pass of the row itself, the islands that continue still wait for theirs.
                    if (first_idx != size_t(-1))
                        pending_tips.clear();
                    if (held_back.empty())
                        continue;
                    held_back = union_ex(held_back);
                    for (const size_t plan_idx : {first_idx, closing_idx}) {
                        if (plan_idx == size_t(-1))
                            continue;
                        SubLayerPlan& pass = independent_plans[plan_idx];
                        for (ExPolygons& masks : pass.painted_masks_by_extruder)
                            if (!masks.empty()) {
                                pass.held_back_masks = closing_idx == size_t(-1) ? held_back : intersection_ex(masks, held_back);
                                masks                = diff_ex(masks, held_back);
                                break;
                            }
                    }
                }
            }

            interval.first_sublayer_idx = plans.size();
            previous_row_footprints     = std::move(row_footprints);

            if (settings.local_z_whole_objects && !fixed_state_masks_union.empty()) {
                const size_t fixed_dependency_group = rows.size() + 1;
                for (size_t extruder_idx = 0; extruder_idx < fixed_state_masks_by_extruder.size(); ++extruder_idx) {
                    if (fixed_state_masks_by_extruder[extruder_idx].empty())
                        continue;
                    SubLayerPlan plan;
                    plan.layer_id         = interval.layer_id;
                    plan.pass_index       = independent_plans.size();
                    plan.split_interval   = true;
                    plan.z_lo             = interval.z_lo;
                    plan.z_hi             = interval.z_hi;
                    plan.print_z          = interval.z_hi;
                    plan.flow_height      = interval.base_height;
                    plan.dependency_group = fixed_dependency_group;
                    plan.dependency_order = extruder_idx;
                    plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    append(plan.fixed_painted_masks_by_extruder[extruder_idx], fixed_state_masks_by_extruder[extruder_idx]);
                    independent_plans.emplace_back(std::move(plan));
                    ++split_passes_total;
                    ++split_passes_with_painted_masks;
                }
            }

            std::sort(independent_plans.begin(), independent_plans.end(), independent_local_z_pass_less);

            double min_pass_height = interval.base_height;
            double max_pass_height = 0.0;
            for (size_t pass_idx = 0; pass_idx < independent_plans.size(); ++pass_idx) {
                SubLayerPlan& plan = independent_plans[pass_idx];
                plan.pass_index    = pass_idx;
                min_pass_height    = std::min(min_pass_height, plan.flow_height);
                max_pass_height    = std::max(max_pass_height, plan.flow_height);
                plans.emplace_back(std::move(plan));
                ++interval.sublayer_count;
                ++total_generated_sublayer_cnt;
            }
            interval.sublayer_height = independent_plans.empty() ? interval.base_height : min_pass_height;

            BOOST_LOG_TRIVIAL(debug) << "Local-Z independent interval"
                                     << " object=" << object_name << " layer_id=" << layer_id << " base_height=" << interval.base_height
                                     << " pass_count=" << interval.sublayer_count
                                     << " pass_min_height=" << (interval.sublayer_count == 0 ? 0.0 : min_pass_height)
                                     << " pass_max_height=" << max_pass_height << " active_mixed_definitions=" << active_mixed_definitions
                                     << " managed_mask_count=" << interval.managed_masks.size();

            for (size_t i = 0; i < rows.size(); ++i)
                rows[i].state.was_active = row_active_this_layer[i];
            intervals.emplace_back(std::move(interval));
            continue;
        }

        for (auto& row : rows)
            row.state.independent = IndependentCadenceState{};
        for (LocalZIndependentRowFootprint& footprint : previous_row_footprints)
            footprint = LocalZIndependentRowFootprint{};
        for (std::vector<LocalZPendingTip>& pending_tips : row_pending_tips)
            pending_tips.clear();

        std::vector<std::vector<double>> isolated_row_pass_heights(rows.size());
        bool                             isolated_multi_row_mode = false;
        if (interval.has_mixed_paint && subdivide_this_layer && settings.preferred_a <= EPSILON && settings.preferred_b <= EPSILON &&
            active_mixed_definitions > 1) {
            size_t isolated_rows_with_split = 0;
            for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
                if (row_active_this_layer[row_idx] == 0)
                    continue;

                std::vector<double> row_passes;
                if (rows[row_idx].uses_direct_solver != 0) {
                    row_passes = build_direct_pass_heights_for_definition(row_idx, layer_id, interval.base_height);
                } else {
                    double                  row_h_a           = 0.0;
                    double                  row_h_b           = 0.0;
                    const LocalZActivePair& active_pair       = row_active_pairs[row_idx];
                    const int               row_mix_b_percent = active_pair.valid_pair(num_physical) ? active_pair.mix_b_percent :
                                                                                                       rows[row_idx].definition.mix_b_percent;
                    const bool row_is_gradient = effective_gradient_heights_for_definition(row_idx, layer_id, interval.base_height, row_h_a,
                                                                                           row_h_b);
                    if (!row_is_gradient)
                        compute_local_z_component_heights(row_mix_b_percent, interval.base_height, rows[row_idx].min_sublayer_height,
                                                          row_h_a, row_h_b);
                    if (row_is_gradient)
                        std::swap(row_h_a, row_h_b);
                    row_passes = (row_is_gradient || active_pair.uses_layer_cycle_sequence) ?
                                     build_local_z_two_pass_heights(interval.base_height, rows[row_idx].min_sublayer_height, row_h_a,
                                                                    row_h_b) :
                                     build_local_z_alternating_pass_heights(interval.base_height, rows[row_idx].min_sublayer_height,
                                                                            row_h_a, row_h_b);
                }
                if (row_passes.empty())
                    row_passes.emplace_back(interval.base_height);
                if (!sanitize_local_z_pass_heights(row_passes, interval.base_height, rows[row_idx].min_sublayer_height))
                    row_passes = build_uniform_local_z_pass_heights(interval.base_height, rows[row_idx].min_sublayer_height);
                if (row_passes.size() > 1)
                    ++isolated_rows_with_split;
                isolated_row_pass_heights[row_idx] = std::move(row_passes);
            }
            if (isolated_rows_with_split > 0) {
                isolated_multi_row_mode = true;
                ++alternating_height_intervals;
            }
        }

        std::vector<double> pass_heights;
        if (interval.has_mixed_paint && subdivide_this_layer && !isolated_multi_row_mode) {
            // Local-Z mode emits an A/B pair for mixed regions and derives its
            // direct thickness ratio from the nominal layer height.
            if (settings.preferred_a <= EPSILON && settings.preferred_b <= EPSILON) {
                if (dominant_mixed_idx < rows.size() && rows[dominant_mixed_idx].uses_direct_solver != 0) {
                    pass_heights = build_direct_pass_heights_for_definition(dominant_mixed_idx, layer_id, interval.base_height);
                    if (pass_heights.size() > 1)
                        ++alternating_height_intervals;
                } else if (dominant_gradient_valid) {
                    if (dominant_is_gradient) {
                        pass_heights = build_local_z_two_pass_heights(interval.base_height, shared_min_sublayer_height,
                                                                      dominant_gradient_h_b, dominant_gradient_h_a);
                    } else {
                        const bool dominant_uses_pair_cycle = dominant_mixed_idx < rows.size() &&
                                                              row_active_pairs[dominant_mixed_idx].uses_layer_cycle_sequence;
                        pass_heights = dominant_uses_pair_cycle ?
                                           build_local_z_two_pass_heights(interval.base_height, shared_min_sublayer_height,
                                                                          dominant_gradient_h_a, dominant_gradient_h_b) :
                                           build_local_z_alternating_pass_heights(interval.base_height, shared_min_sublayer_height,
                                                                                  dominant_gradient_h_a, dominant_gradient_h_b);
                    }
                    if (pass_heights.size() > 1)
                        ++alternating_height_intervals;
                } else {
                    pass_heights = build_uniform_local_z_pass_heights(interval.base_height, shared_min_sublayer_height);
                }
            } else {
                pass_heights = build_local_z_pass_heights(interval.base_height, shared_min_sublayer_height, settings.preferred_a,
                                                          settings.preferred_b);
            }
        } else
            pass_heights.emplace_back(interval.base_height);

        if (interval.has_mixed_paint) {
            if (!sanitize_local_z_pass_heights(pass_heights, interval.base_height, shared_min_sublayer_height))
                pass_heights = build_uniform_local_z_pass_heights(interval.base_height, shared_min_sublayer_height);
        }

        // Ordinary two-color rows keep the planner's A/B order, just like isolated
        // rows. Sorting only single-row layers by height reverses their cadence
        // when a neighboring mixed region starts or ends.
        // Retain the existing height ordering for multicolor and pair-cycle rows.
        const bool uses_multicolor_order = dominant_mixed_idx < rows.size() &&
                                           (rows[dominant_mixed_idx].uses_direct_solver != 0 ||
                                            row_active_pairs[dominant_mixed_idx].uses_layer_cycle_sequence);
        if (uses_multicolor_order && !dominant_is_gradient && interval.has_mixed_paint && settings.preferred_a <= EPSILON &&
            settings.preferred_b <= EPSILON && pass_heights.size() == 2 && pass_heights[0] > pass_heights[1]) {
            std::swap(pass_heights[0], pass_heights[1]);
        }

        size_t pass_count_for_log      = pass_heights.size();
        double pass_min_height_for_log = pass_heights.empty() ? 0.0 : *std::min_element(pass_heights.begin(), pass_heights.end());
        double pass_max_height_for_log = pass_heights.empty() ? 0.0 : *std::max_element(pass_heights.begin(), pass_heights.end());

        const bool split_interval                 = interval.has_mixed_paint && (isolated_multi_row_mode || pass_heights.size() > 1);
        const bool force_height_resolve           = true;
        auto       build_whole_object_fixed_plans = [&](size_t first_pass_index) {
            std::vector<SubLayerPlan> fixed_plans;
            if (!settings.local_z_whole_objects || !subdivide_this_layer || fixed_state_masks_union.empty() ||
                interval.base_height <= EPSILON)
                return fixed_plans;

            const std::vector<double> fixed_z_cuts{interval.z_lo, interval.z_lo + 0.5 * interval.base_height, interval.z_hi};
            const size_t              fixed_pass_count       = fixed_z_cuts.size() - 1;
            const size_t              fixed_dependency_group = rows.size() + 1;
            for (size_t fixed_pass_idx = 0; fixed_pass_idx < fixed_pass_count; ++fixed_pass_idx) {
                const double z_lo        = fixed_z_cuts[fixed_pass_idx];
                const double z_hi        = fixed_z_cuts[fixed_pass_idx + 1];
                const double pass_height = z_hi - z_lo;
                if (pass_height <= EPSILON)
                    continue;

                const std::vector<ExPolygons> fixed_masks_for_pass =
                    build_local_z_transition_fixed_masks_for_pass(fixed_state_masks_by_extruder, prev_fixed_state_masks_by_extruder,
                                                                        next_fixed_state_masks_by_extruder, fixed_pass_idx, fixed_pass_count);

                SubLayerPlan fixed_plan;
                fixed_plan.layer_id         = interval.layer_id;
                fixed_plan.pass_index       = first_pass_index + fixed_plans.size();
                fixed_plan.split_interval   = true;
                fixed_plan.z_lo             = z_lo;
                fixed_plan.z_hi             = z_hi;
                fixed_plan.print_z          = z_hi;
                fixed_plan.flow_height      = pass_height;
                fixed_plan.dependency_group = fixed_dependency_group;
                fixed_plan.dependency_order = fixed_pass_idx;
                fixed_plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
                fixed_plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());

                bool plan_has_fixed_masks = false;
                for (size_t extruder_idx = 0;
                     extruder_idx < fixed_masks_for_pass.size() && extruder_idx < fixed_plan.fixed_painted_masks_by_extruder.size();
                     ++extruder_idx) {
                    if (fixed_masks_for_pass[extruder_idx].empty())
                        continue;
                    append(fixed_plan.fixed_painted_masks_by_extruder[extruder_idx], fixed_masks_for_pass[extruder_idx]);
                    plan_has_fixed_masks = true;
                }
                if (!plan_has_fixed_masks)
                    continue;

                for (ExPolygons& masks : fixed_plan.fixed_painted_masks_by_extruder)
                    if (masks.size() > 1)
                        masks = union_ex(masks);
                fixed_plans.emplace_back(std::move(fixed_plan));
            }
            return fixed_plans;
        };
        if (split_interval) {
            ++split_intervals;
            bool interval_has_split_painted_masks = false;
            if (isolated_multi_row_mode) {
                std::vector<SubLayerPlan> isolated_plans;
                isolated_plans.reserve(std::max<size_t>(2, active_mixed_definitions * 2));

                for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
                    if (row_active_this_layer[row_idx] == 0)
                        continue;
                    const ExPolygons& state_masks = row_state_masks[row_idx];
                    if (state_masks.empty())
                        continue;

                    const std::vector<double>& row_passes_raw         = isolated_row_pass_heights[row_idx];
                    const std::vector<double>  row_passes             = row_passes_raw.empty() ? std::vector<double>{interval.base_height} :
                                                                                                 row_passes_raw;
                    const LocalZActivePair&    active_pair            = row_active_pairs[row_idx];
                    const bool                 uses_direct_multicolor = rows[row_idx].uses_direct_solver != 0;
                    const bool                 valid_pair             = active_pair.valid_pair(num_physical);
                    const int orientation_cadence_index = active_pair.uses_layer_cycle_sequence ? rows[row_idx].state.pair_cycle_index :
                                                                                                  rows[row_idx].state.cadence_index;
                    const std::vector<unsigned int> direct_sequence = uses_direct_multicolor ?
                                                                          build_direct_sequence_for_definition(row_idx, layer_id,
                                                                                                               row_passes) :
                                                                          std::vector<unsigned int>();

                    bool start_with_a = true;
                    if (!uses_direct_multicolor && valid_pair && settings.preferred_a <= EPSILON && settings.preferred_b <= EPSILON) {
                        double     row_h_a         = 0.0;
                        double     row_h_b         = 0.0;
                        const bool row_is_gradient = effective_gradient_heights_for_definition(row_idx, layer_id, interval.base_height,
                                                                                               row_h_a, row_h_b);
                        if (!row_is_gradient)
                            compute_local_z_component_heights(active_pair.mix_b_percent, interval.base_height, shared_min_sublayer_height,
                                                              row_h_a, row_h_b);
                        start_with_a = row_is_gradient ?
                                           false :
                                           choose_local_z_start_with_component_a(row_passes, row_h_a, row_h_b, orientation_cadence_index);
                    }

                    double z_cursor             = interval.z_lo;
                    bool   row_used             = false;
                    size_t row_dependency_order = 0;
                    for (size_t pass_i = 0; pass_i < row_passes.size(); ++pass_i) {
                        if (z_cursor >= interval.z_hi - EPSILON)
                            break;

                        const double pass_height = std::min<double>(row_passes[pass_i], interval.z_hi - z_cursor);
                        if (pass_height <= EPSILON)
                            continue;
                        const double z_next = std::min<double>(interval.z_hi, z_cursor + pass_height);

                        SubLayerPlan plan;
                        plan.layer_id         = interval.layer_id;
                        plan.pass_index       = isolated_plans.size();
                        plan.split_interval   = true;
                        plan.z_lo             = z_cursor;
                        plan.z_hi             = z_next;
                        plan.print_z          = z_next;
                        plan.flow_height      = pass_height;
                        plan.dependency_group = row_idx + 1;
                        plan.dependency_order = row_dependency_order++;
                        plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
                        plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
                        ++split_passes_total;
                        ++forced_height_resolve_calls;

                        unsigned int target_extruder = 0;
                        if (uses_direct_multicolor) {
                            if (pass_i < direct_sequence.size())
                                target_extruder = direct_sequence[pass_i];
                        } else if (valid_pair) {
                            const bool even_pass = (pass_i % 2) == 0;
                            target_extruder      = even_pass ? (start_with_a ? active_pair.component_a : active_pair.component_b) :
                                                               (start_with_a ? active_pair.component_b : active_pair.component_a);
                            ++strict_ab_assignments;
                        }
                        if (target_extruder == 0) {
                            const unsigned int state_id = row_state_ids[row_idx];
                            if (state_id != 0) {
                                const int resolve_cadence_index = active_pair.uses_layer_cycle_sequence ?
                                                                      rows[row_idx].state.pair_cycle_index :
                                                                      rows[row_idx].state.cadence_index;
                                target_extruder = mixed_mgr.resolve(state_id, num_physical, resolve_cadence_index, float(plan.print_z),
                                                                    float(plan.flow_height), force_height_resolve);
                            }
                        }
                        if (target_extruder == 0 || target_extruder > num_physical) {
                            ++forced_height_resolve_invalid_target;
                        } else {
                            append(plan.painted_masks_by_extruder[target_extruder - 1], state_masks);
                            if (!uses_direct_multicolor && row_idx < rows.size() && rows[row_idx].is_gradient != 0)
                                rows[row_idx].state.last_gradient_extruder = target_extruder;
                            ++split_passes_with_painted_masks;
                            interval_has_split_painted_masks = true;
                        }
                        for (ExPolygons& masks : plan.painted_masks_by_extruder)
                            if (masks.size() > 1)
                                masks = union_ex(masks);

                        isolated_plans.emplace_back(std::move(plan));
                        row_used = true;
                        if (!uses_direct_multicolor && !active_pair.uses_layer_cycle_sequence)
                            ++rows[row_idx].state.cadence_index;
                        z_cursor = z_next;
                    }
                    if (row_used && !uses_direct_multicolor && active_pair.uses_layer_cycle_sequence)
                        ++rows[row_idx].state.pair_cycle_index;
                }

                if (!isolated_plans.empty()) {
                    std::sort(isolated_plans.begin(), isolated_plans.end(), isolated_local_z_pass_less);

                    std::vector<SubLayerPlan> fixed_plans = build_whole_object_fixed_plans(isolated_plans.size());
                    if (!fixed_plans.empty()) {
                        isolated_plans.insert(isolated_plans.end(), std::make_move_iterator(fixed_plans.begin()),
                                              std::make_move_iterator(fixed_plans.end()));
                        std::sort(isolated_plans.begin(), isolated_plans.end(), isolated_local_z_pass_less);
                    }

                    double min_flow_height = isolated_plans.front().flow_height;
                    double max_flow_height = isolated_plans.front().flow_height;
                    for (size_t idx = 0; idx < isolated_plans.size(); ++idx) {
                        isolated_plans[idx].pass_index = idx;
                        min_flow_height                = std::min(min_flow_height, isolated_plans[idx].flow_height);
                        max_flow_height                = std::max(max_flow_height, isolated_plans[idx].flow_height);
                        for (ExPolygons& masks : isolated_plans[idx].painted_masks_by_extruder)
                            if (masks.size() > 1)
                                masks = union_ex(masks);
                        for (ExPolygons& masks : isolated_plans[idx].fixed_painted_masks_by_extruder)
                            if (masks.size() > 1)
                                masks = union_ex(masks);
                        if (std::any_of(isolated_plans[idx].fixed_painted_masks_by_extruder.begin(),
                                        isolated_plans[idx].fixed_painted_masks_by_extruder.end(),
                                        [](const ExPolygons& masks) { return !masks.empty(); })) {
                            ++split_passes_with_painted_masks;
                            interval_has_split_painted_masks = true;
                        }
                    }
                    interval.sublayer_height = min_flow_height;
                    pass_count_for_log       = isolated_plans.size();
                    pass_min_height_for_log  = min_flow_height;
                    pass_max_height_for_log  = max_flow_height;
                    for (SubLayerPlan& plan : isolated_plans) {
                        plans.emplace_back(std::move(plan));
                        ++interval.sublayer_count;
                        ++total_generated_sublayer_cnt;
                    }
                }
            } else {
                // Derive per-row orientation against pass heights so each mixed row
                // maps thicker/thinner subpasses to the intended component.
                std::vector<uint8_t>                   start_with_component_a(rows.size(), uint8_t(1));
                std::vector<std::vector<unsigned int>> row_direct_pass_sequences(rows.size());
                size_t                                 single_dependency_group = 0;
                size_t                                 active_dependency_rows  = 0;
                for (size_t row_idx = 0; row_idx < row_state_masks.size(); ++row_idx) {
                    if (row_state_masks[row_idx].empty() || row_state_ids[row_idx] == 0)
                        continue;
                    ++active_dependency_rows;
                    single_dependency_group = row_idx + 1;
                }
                if (active_dependency_rows != 1)
                    single_dependency_group = 0;
                if (settings.preferred_a <= EPSILON && settings.preferred_b <= EPSILON) {
                    for (size_t row_idx = 0; row_idx < row_active_this_layer.size(); ++row_idx) {
                        if (row_active_this_layer[row_idx] == 0 || !local_z_eligible_mixed_definition(rows[row_idx].definition))
                            continue;
                        if (rows[row_idx].uses_direct_solver != 0) {
                            row_direct_pass_sequences[row_idx] = build_direct_sequence_for_definition(row_idx, layer_id, pass_heights);
                            continue;
                        }

                        const LocalZActivePair& active_pair = row_active_pairs[row_idx];
                        if (!active_pair.valid_pair(num_physical))
                            continue;

                        double    row_h_a                   = 0.0;
                        double    row_h_b                   = 0.0;
                        const int orientation_cadence_index = active_pair.uses_layer_cycle_sequence ? rows[row_idx].state.pair_cycle_index :
                                                                                                      rows[row_idx].state.cadence_index;
                        const bool row_is_gradient = effective_gradient_heights_for_definition(row_idx, layer_id, interval.base_height,
                                                                                               row_h_a, row_h_b);
                        if (!row_is_gradient)
                            compute_local_z_component_heights(active_pair.mix_b_percent, interval.base_height, shared_min_sublayer_height,
                                                              row_h_a, row_h_b);
                        start_with_component_a[row_idx] = row_is_gradient ?
                                                              uint8_t(0) :
                                                              (choose_local_z_start_with_component_a(pass_heights, row_h_a, row_h_b,
                                                                                                     orientation_cadence_index) ?
                                                                   uint8_t(1) :
                                                                   uint8_t(0));
                    }
                }

                double z_cursor          = interval.z_lo;
                size_t pass_idx          = 0;
                interval.sublayer_height = *std::min_element(pass_heights.begin(), pass_heights.end());
                std::vector<uint8_t> row_seen_sequence_in_interval(rows.size(), uint8_t(0));
                for (const double pass_height_nominal : pass_heights) {
                    if (z_cursor >= interval.z_hi - EPSILON)
                        break;
                    const double pass_height = std::min<double>(pass_height_nominal, interval.z_hi - z_cursor);
                    const double z_next      = std::min<double>(interval.z_hi, z_cursor + pass_height);

                    SubLayerPlan plan;
                    plan.layer_id         = interval.layer_id;
                    plan.pass_index       = pass_idx;
                    plan.split_interval   = true;
                    plan.z_lo             = z_cursor;
                    plan.z_hi             = z_next;
                    plan.print_z          = z_next;
                    plan.flow_height      = pass_height;
                    plan.dependency_group = single_dependency_group;
                    plan.dependency_order = pass_idx;
                    plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
                    ++split_passes_total;
                    bool                 pass_has_painted_masks = false;
                    std::vector<uint8_t> row_seen_in_pass(rows.size(), uint8_t(0));

                    for (size_t row_idx = 0; row_idx < row_state_masks.size(); ++row_idx) {
                        const ExPolygons& state_masks = row_state_masks[row_idx];
                        if (state_masks.empty())
                            continue;

                        const unsigned int state_id = row_state_ids[row_idx];
                        if (state_id == 0)
                            continue;
                        const MixedFilament& definition = rows[row_idx].definition;
                        if (!local_z_eligible_mixed_definition(definition))
                            continue;
                        const LocalZActivePair& active_pair            = row_active_pairs[row_idx];
                        const bool              uses_direct_multicolor = rows[row_idx].uses_direct_solver != 0;
                        row_seen_in_pass[row_idx]                      = uint8_t(1);
                        if (!uses_direct_multicolor && active_pair.uses_layer_cycle_sequence)
                            row_seen_sequence_in_interval[row_idx] = uint8_t(1);
                        ++forced_height_resolve_calls;
                        unsigned int target_extruder = 0;
                        if (uses_direct_multicolor) {
                            if (pass_idx < row_direct_pass_sequences[row_idx].size())
                                target_extruder = row_direct_pass_sequences[row_idx][pass_idx];
                        } else if (active_pair.valid_pair(num_physical)) {
                            const bool start_a   = start_with_component_a[row_idx] != 0;
                            const bool even_pass = (pass_idx % 2) == 0;
                            // Local-Z mode alternates A/B on every subpass.
                            target_extruder = even_pass ? (start_a ? active_pair.component_a : active_pair.component_b) :
                                                          (start_a ? active_pair.component_b : active_pair.component_a);
                            ++strict_ab_assignments;
                        }
                        if (target_extruder == 0) {
                            const int resolve_cadence_index = active_pair.uses_layer_cycle_sequence ? rows[row_idx].state.pair_cycle_index :
                                                                                                      rows[row_idx].state.cadence_index;
                            target_extruder = mixed_mgr.resolve(state_id, num_physical, resolve_cadence_index, float(plan.print_z),
                                                                float(plan.flow_height), force_height_resolve);
                        }
                        if (target_extruder == 0 || target_extruder > num_physical) {
                            ++forced_height_resolve_invalid_target;
                            continue;
                        }
                        append(plan.painted_masks_by_extruder[target_extruder - 1], state_masks);
                        if (!uses_direct_multicolor && row_idx < rows.size() && rows[row_idx].is_gradient != 0)
                            rows[row_idx].state.last_gradient_extruder = target_extruder;
                        pass_has_painted_masks = true;
                    }
                    for (ExPolygons& masks : plan.painted_masks_by_extruder)
                        if (masks.size() > 1)
                            masks = union_ex(masks);
                    for (ExPolygons& masks : plan.fixed_painted_masks_by_extruder)
                        if (masks.size() > 1)
                            masks = union_ex(masks);
                    if (pass_has_painted_masks) {
                        ++split_passes_with_painted_masks;
                        interval_has_split_painted_masks = true;
                    }

                    plans.emplace_back(std::move(plan));
                    ++interval.sublayer_count;
                    ++total_generated_sublayer_cnt;
                    ++pass_idx;
                    for (size_t mixed_idx = 0; mixed_idx < row_seen_in_pass.size(); ++mixed_idx)
                        if (row_seen_in_pass[mixed_idx] != 0 && rows[mixed_idx].uses_pair_cycle == 0 &&
                            rows[mixed_idx].uses_direct_solver == 0)
                            ++rows[mixed_idx].state.cadence_index;
                    z_cursor = z_next;
                }
                std::vector<SubLayerPlan> fixed_plans = build_whole_object_fixed_plans(pass_idx);
                for (SubLayerPlan& fixed_plan : fixed_plans) {
                    interval.sublayer_height = std::min(interval.sublayer_height, fixed_plan.flow_height);
                    plans.emplace_back(std::move(fixed_plan));
                    ++interval.sublayer_count;
                    ++total_generated_sublayer_cnt;
                    ++split_passes_with_painted_masks;
                    interval_has_split_painted_masks = true;
                }
                for (size_t row_idx = 0; row_idx < row_seen_sequence_in_interval.size(); ++row_idx)
                    if (row_seen_sequence_in_interval[row_idx] != 0 && rows[row_idx].uses_direct_solver == 0)
                        ++rows[row_idx].state.pair_cycle_index;
            }
            if (!interval_has_split_painted_masks)
                ++split_intervals_without_painted_masks;
        } else {
            if (interval.has_mixed_paint)
                ++non_split_mixed_intervals;
            SubLayerPlan plan;
            plan.layer_id         = interval.layer_id;
            plan.pass_index       = 0;
            plan.split_interval   = false;
            plan.z_lo             = interval.z_lo;
            plan.z_hi             = interval.z_hi;
            plan.print_z          = interval.z_hi;
            plan.flow_height      = interval.base_height;
            plan.dependency_order = 0;
            plan.painted_masks_by_extruder.assign(num_physical, ExPolygons());
            plan.fixed_painted_masks_by_extruder.assign(num_physical, ExPolygons());
            std::vector<uint8_t> row_seen_in_interval(rows.size(), uint8_t(0));

            for (size_t row_idx = 0; row_idx < row_state_masks.size(); ++row_idx) {
                const ExPolygons& state_masks = row_state_masks[row_idx];
                if (state_masks.empty())
                    continue;

                const unsigned int state_id = row_state_ids[row_idx];
                if (state_id == 0)
                    continue;
                const MixedFilament& definition = rows[row_idx].definition;
                if (!local_z_eligible_mixed_definition(definition))
                    continue;
                row_seen_in_interval[row_idx] = uint8_t(1);
                ++forced_height_resolve_calls;
                unsigned int target_extruder = 0;
                if (rows[row_idx].uses_direct_solver != 0) {
                    const std::vector<unsigned int> direct_sequence = build_direct_sequence_for_definition(row_idx, layer_id,
                                                                                                           std::vector<double>{
                                                                                                               interval.base_height});
                    if (!direct_sequence.empty())
                        target_extruder = direct_sequence.front();
                } else {
                    const int resolve_cadence_index = rows[row_idx].uses_pair_cycle != 0 ? rows[row_idx].state.pair_cycle_index :
                                                                                           rows[row_idx].state.cadence_index;
                    target_extruder                 = mixed_mgr.resolve(state_id, num_physical, resolve_cadence_index, float(plan.print_z),
                                                                        float(plan.flow_height), force_height_resolve);
                }
                if (target_extruder == 0 || target_extruder > num_physical) {
                    ++forced_height_resolve_invalid_target;
                    continue;
                }
                append(plan.painted_masks_by_extruder[target_extruder - 1], state_masks);
                if (row_idx < rows.size() && rows[row_idx].is_gradient != 0)
                    rows[row_idx].state.last_gradient_extruder = target_extruder;
            }
            for (size_t extruder_idx = 0; extruder_idx < fixed_state_masks_by_extruder.size(); ++extruder_idx)
                if (!fixed_state_masks_by_extruder[extruder_idx].empty())
                    append(plan.fixed_painted_masks_by_extruder[extruder_idx], fixed_state_masks_by_extruder[extruder_idx]);
            for (ExPolygons& masks : plan.painted_masks_by_extruder)
                if (masks.size() > 1)
                    masks = union_ex(masks);
            for (ExPolygons& masks : plan.fixed_painted_masks_by_extruder)
                if (masks.size() > 1)
                    masks = union_ex(masks);

            plans.emplace_back(std::move(plan));
            interval.sublayer_count = 1;
            ++total_generated_sublayer_cnt;
            for (size_t mixed_idx = 0; mixed_idx < row_seen_in_interval.size(); ++mixed_idx)
                if (row_seen_in_interval[mixed_idx] != 0)
                    if (rows[mixed_idx].uses_direct_solver == 0)
                        (rows[mixed_idx].uses_pair_cycle != 0 ? rows[mixed_idx].state.pair_cycle_index :
                                                                rows[mixed_idx].state.cadence_index)++;
        }

        if (interval.has_mixed_paint) {
            BOOST_LOG_TRIVIAL(debug) << "Local-Z interval"
                                     << " object=" << object_name << " layer_id=" << layer_id << " base_height=" << interval.base_height
                                     << " subdivision_allowed=" << (subdivide_this_layer ? 1 : 0) << " split=" << split_interval
                                     << " isolated_multi_row_mode=" << (isolated_multi_row_mode ? 1 : 0)
                                     << " active_mixed_definitions=" << active_mixed_definitions
                                     << " active_row_mask_components=" << active_row_mask_components
                                     << " active_row_mask_vertices=" << active_row_mask_vertices << " mixed_states=" << mixed_state_count
                                     << " pass_count=" << pass_count_for_log << " pass_min_height=" << pass_min_height_for_log
                                     << " pass_max_height=" << pass_max_height_for_log << " mixed_mask_count=" << mixed_masks.size();
        }

        for (size_t i = 0; i < rows.size(); ++i)
            rows[i].state.was_active = row_active_this_layer[i];
        intervals.emplace_back(std::move(interval));
    }

    if (!intervals.empty() && !plans.empty()) {
        print_object.set_local_z_plan(std::move(intervals), std::move(plans));
        BOOST_LOG_TRIVIAL(warning) << "Local-Z plan built"
                                   << " object=" << object_name << " mixed_intervals=" << mixed_intervals
                                   << " split_intervals=" << split_intervals << " non_split_mixed_intervals=" << non_split_mixed_intervals
                                   << " split_intervals_without_painted_masks=" << split_intervals_without_painted_masks
                                   << " sublayer_passes=" << total_generated_sublayer_cnt << " split_passes_total=" << split_passes_total
                                   << " split_passes_with_painted_masks=" << split_passes_with_painted_masks
                                   << " alternating_height_intervals=" << alternating_height_intervals
                                   << " strict_ab_assignments=" << strict_ab_assignments
                                   << " mixed_state_layers=" << total_mixed_state_layers
                                   << " forced_height_resolve_calls=" << forced_height_resolve_calls
                                   << " forced_height_resolve_invalid_target=" << forced_height_resolve_invalid_target
                                   << " nozzle_height_limits=1" << " preferred_a=" << settings.preferred_a
                                   << " preferred_b=" << settings.preferred_b;
    } else {
        BOOST_LOG_TRIVIAL(warning) << "Local-Z plan empty after build"
                                   << " object=" << object_name << " intervals=" << intervals.size() << " plans=" << plans.size()
                                   << " mixed_intervals=" << mixed_intervals;
    }
}

bool finalize_local_z_plan(PrintObject& print_object, LocalZPlanningInput input, const std::function<void()>& throw_on_cancel)
{
    bool         height_limits_violated = false;
    const Print* print                  = print_object.print();
    if (input.segmentation.empty()) {
        input.segmentation              = whole_object_local_z_segmentation_by_mixed_wall(print_object, local_z_enabled_mixed_rows(*print));
        input.whole_object_scope_active = true;
    } else {
        // Slicing repair may discard empty layers from the bottom and renumber
        // the remaining Layer IDs. Keep the captured paint channels aligned.
        if (input.segmentation.size() > print_object.layer_count()) {
            const size_t removed = input.segmentation.size() - print_object.layer_count();
            input.segmentation.erase(input.segmentation.begin(), input.segmentation.begin() + removed);
            if (!input.nominal_zones.empty())
                input.nominal_zones.erase(input.nominal_zones.begin(), input.nominal_zones.begin() + removed);
        }
        for (size_t i = 0; i < input.segmentation.size(); ++i) {
            throw_on_cancel();
            const ExPolygons domain = collect_layer_region_slices(*print_object.get_layer(int(i)));
            for (ExPolygons& masks : input.segmentation[i])
                if (!masks.empty())
                    masks = intersection_ex(masks, domain);
            if (!input.nominal_zones.empty())
                for (LocalZNominalZone& zone : input.nominal_zones[i])
                    zone.islands = intersection_ex(zone.islands, domain);
        }
    }
    if (!input.segmentation.empty())
        build_local_z_plan(print_object, input.segmentation, input.nominal_zones, input.whole_object_scope_active, throw_on_cancel,
                           height_limits_violated);
    return height_limits_violated;
}

} // namespace Slic3r
