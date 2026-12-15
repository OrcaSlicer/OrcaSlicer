#include "LayerAlignment.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r::LayerAlignment {
namespace {

using Wide = std::int64_t;
using Targets = std::map<Z, bool>;

// Refuse impractically large dense searches instead of returning a greedy
// approximation as an optimum. Exact inputs use one state per distinct Z.
constexpr Wide max_states = 2'000'000;
constexpr Wide max_edges = 100'000'000;
constexpr Wide max_layers = 1'000'000;

Result failure(const std::string &message)
{
    Result result;
    result.error = message;
    return result;
}

Z ceil_div(Z x, Z y)
{
    return x / y + (x % y != 0);
}

// A span of d fits n layers iff n * min <= d <= n * max. Zero
// means two surfaces share a boundary, reported explicitly to the caller.
bool printable(Z d, const Settings &s)
{
    return d >= 0 && ceil_div(d, s.max) <= d / s.min;
}

struct Span {
    Z    count;
    Wide delta;
    Z    changed;
};

// For a fixed layer count the least L1 thickness change is |d - n * nominal|.
// It is attained by making all corrections in one direction. Only the two
// feasible counts bracketing the nominal count can minimize that quantity.
Span best_span(Z d, const Settings &s)
{
    const Z lo = ceil_div(d, s.max);
    const Z hi = d / s.min;
    auto span = [&](Z n) {
        const Wide delta = d - Wide(n) * s.nominal;
        const Z slack = delta < 0 ? s.nominal - s.min : s.max - s.nominal;
        const Z changed = delta == 0 ? 0 : Z((std::abs(delta) - 1) / slack + 1);
        return Span{n, delta, changed};
    };
    const Z n = std::clamp(d / s.nominal, lo, hi);
    const Span a = span(n);
    if (n == hi)
        return a;
    const Span b = span(n + 1);
    return std::make_pair(std::abs(a.delta), a.changed) <= std::make_pair(std::abs(b.delta), b.changed) ? a : b;
}

// Center the fewest changed layers, breaking center ties toward the bed.
// Divide the correction evenly within that block, including odd micrometres.
void append_span(std::vector<Z> &layers, const Span &span, Z nominal)
{
    const Z begin = (span.count - span.changed) / 2;
    for (Z i = 0; i < span.count; ++i) {
        Z height = nominal;
        const Z j = i - begin;
        if (j >= 0 && j < span.changed) {
            height += Z(span.delta / span.changed);
            if (j < std::abs(span.delta % span.changed))
                height += span.delta < 0 ? -1 : 1;
        }
        layers.push_back(layers.back() + height);
    }
}

struct Window {
    Z lo;
    Z hi;
};

// Once the locked Zs are printable, any layer stack through them has a
// boundary within half a maximum layer of every target above the first
// layer (extend nominally above the last lock). No wider search is needed.
Window window(Z target, bool locked, Z radius, const Settings &s)
{
    if (target <= s.first)
        return {s.first, s.first};
    const Z r = locked ? 0 : std::min(radius, s.max / 2);
    return {std::max(s.first, target - r), target + r};
}

bool within_budget(const Settings &s, const Targets &targets, Z radius)
{
    Wide states = 0, edges = 0, prev_width = 1;
    for (auto [z, locked] : targets) {
        const auto [a, b] = window(z, locked, radius, s);
        const Wide width = Wide(b) - a + 1;
        states += width;
        edges += width * prev_width;
        if (states > max_states || edges > max_edges)
            return false;
        prev_width = width;
    }
    return true;
}

// Pass 1 finds the minimax radius. A single lexicographic cost per endpoint
// would be unsound here: a later larger error can erase an earlier peak
// advantage and make a previously discarded lower-sum path preferable.
bool reachable(const Settings &s, const Targets &targets, Z radius)
{
    std::vector<Z> prev{s.first}, next;
    for (auto [target, locked] : targets) {
        next.clear();
        const auto [lo, hi] = window(target, locked, radius, s);
        for (Z z = lo; z <= hi; ++z) {
            if (std::any_of(prev.begin(), prev.end(), [&](Z p) { return printable(z - p, s); }))
                next.push_back(z);
        }
        if (next.empty())
            return false;
        prev.swap(next);
    }
    return true;
}

struct Cost {
    Wide error = 0;
    Wide change = 0;
    Wide changed_layers = 0;

    bool operator<(const Cost &other) const
    {
        return std::tie(error, change, changed_layers) < std::tie(other.error, other.change, other.changed_layers);
    }
};

struct Node {
    Z      z;
    size_t parent;
    Cost   cost;
};

// Pass 2 is a shortest path through the sorted target windows, now using
// only additive costs. Intermediate layer boundaries need no search states:
// if any is closer to a target, assigning that target to it is also a legal
// path and strictly improves the error sum.
std::vector<Z> best_path(const Settings &s, const Targets &targets, Z radius)
{
    std::vector<std::vector<Node>> rows{{{s.first, 0, {}}}};
    for (auto [target, locked] : targets) {
        const auto [lo, hi] = window(target, locked, radius, s);
        const auto &prev = rows.back();
        std::vector<Node> row;
        for (Z z = lo; z <= hi; ++z) {
            Node best{z, prev.size(), {}};
            for (size_t i = 0; i < prev.size() && prev[i].z <= z; ++i) {
                const Z d = z - prev[i].z;
                if (!printable(d, s))
                    continue;
                const Span span = best_span(d, s);
                Cost cost = prev[i].cost;
                cost.error += std::abs(z - target);
                cost.change += std::abs(span.delta);
                cost.changed_layers += span.changed;
                if (best.parent == prev.size() || cost < best.cost)
                    best = {z, i, cost};
            }
            if (best.parent != prev.size())
                row.push_back(best);
        }
        rows.push_back(std::move(row));
    }
    const auto &last = rows.back();
    auto best = std::min_element(last.begin(), last.end(), [](const Node &a, const Node &b) { return a.cost < b.cost; });
    std::vector<Z> path(targets.size());
    size_t index = size_t(best - last.begin());
    for (size_t i = path.size(); i > 0; --i) {
        const Node &node = rows[i][index];
        path[i - 1] = node.z;
        index = node.parent;
    }
    return path;
}

Z nearest(const std::vector<Z> &layers, Z target)
{
    const auto it = std::lower_bound(layers.begin(), layers.end(), target);
    if (it == layers.end())
        return layers.back();
    return it == layers.begin() || *it - target < target - *(it - 1) ? *it : *(it - 1);
}

} // namespace

void Result::update_matches(const std::vector<Surface> &surfaces)
{
    aligned.resize(surfaces.size());
    deviation.resize(surfaces.size());
    shared.resize(surfaces.size());
    std::map<Z, Z> requests;
    for (size_t i = 0; i < surfaces.size(); ++i) {
        const Z z = nearest(layers, surfaces[i].z);
        aligned[i] = z;
        deviation[i] = z - surfaces[i].z;
        const auto [it, inserted] = requests.emplace(z, surfaces[i].z);
        if (!inserted && it->second != surfaces[i].z)
            it->second = 0; // Zero is never a requested surface.
    }
    for (size_t i = 0; i < aligned.size(); ++i)
        shared[i] = requests.at(aligned[i]) == 0;
}

Result optimize(const Settings &s, const std::vector<Surface> &surfaces)
{
    if (s.first <= 0 || s.min <= 0 || s.nominal < s.min || s.nominal > s.max)
        return failure("Expected a positive first layer and 0 < min <= nominal <= max.");
    if (s.first == std::numeric_limits<Z>::max())
        return failure("First layer is outside the supported micrometre range.");
    Targets targets;
    for (const auto &surface : surfaces) {
        if (surface.z <= 0 || surface.z >= std::numeric_limits<Z>::max() - s.max / 2)
            return failure("Surface Z is outside the supported positive micrometre range.");
        targets[surface.z] |= surface.locked;
        if (targets.size() > size_t(max_states))
            return failure("Too many distinct surfaces.");
    }

    Z previous = s.first;
    for (auto [z, locked] : targets) {
        if (!locked)
            continue;
        if (!printable(z - previous, s))
            return failure("Cannot fit locked boundaries " + std::to_string(previous) + " and " +
                           std::to_string(z) + " um with layer limits " + std::to_string(s.min) +
                           ".." + std::to_string(s.max) + " um.");
        previous = z;
    }

    Z radius = 0;
    if (!reachable(s, targets, 0)) {
        // Errors below the first layer are unavoidable. They contribute to
        // the global maximum even though such requests have just one match.
        Z low = std::max(0, s.first - targets.begin()->first);
        Z high = std::max(low, s.max / 2);
        // Both reachability and exceeding the budget are monotone. Find the
        // first of those events, so an expensive upper bound cannot prevent
        // an inexpensive near-exact solution.
        while (low < high) {
            const Z mid = low + (high - low) / 2;
            if (!within_budget(s, targets, mid) || reachable(s, targets, mid))
                high = mid;
            else
                low = mid + 1;
        }
        radius = low;
        if (!within_budget(s, targets, radius))
            return failure("Alignment search exceeds the state or transition budget.");
    }

    Result result;
    result.layers.push_back(s.first);
    for (Z z : best_path(s, targets, radius)) {
        const Span span = best_span(z - result.layers.back(), s);
        if (Wide(result.layers.size()) + span.count > max_layers)
            return failure("Alignment would require more than one million layers.");
        append_span(result.layers, span, s.nominal);
    }

    result.update_matches(surfaces);
    if (!targets.empty()) {
        const Z last = nearest(result.layers, targets.rbegin()->first);
        result.layers.erase(std::upper_bound(result.layers.begin(), result.layers.end(), last), result.layers.end());
    }
    return result;
}

Result optimize_adaptive(const Settings &s, const std::vector<Surface> &surfaces, const std::vector<Z> &ref)
{
    Result plan = optimize(s, surfaces);
    if (!plan.error.empty())
        return plan;
    if (ref.empty() || ref.front() != s.first || ref.size() > size_t(max_layers))
        return failure("Adaptive layers must start at the configured first layer.");
    for (size_t i = 1; i < ref.size(); ++i)
        if (ref[i] <= ref[i - 1] || ref[i] - ref[i - 1] < s.min || ref[i] - ref[i - 1] > s.max)
            return failure("Adaptive layer thickness is outside profile limits.");

    std::vector<Z> anchors = plan.aligned;
    std::sort(anchors.begin(), anchors.end());
    anchors.erase(std::unique(anchors.begin(), anchors.end()), anchors.end());
    // Keep the curved tail above the last constrained surface. Rejoin the
    // original stack at the first reachable boundary, leaving the rest alone.
    const Z last = anchors.empty() ? s.first : anchors.back();
    auto tail = std::upper_bound(ref.begin(), ref.end(), last);
    while (tail != ref.end() && !printable(*tail - last, s))
        ++tail;
    if (tail != ref.end())
        anchors.push_back(*tail++);

    // Fractional layer index is the integral of the original layer density.
    // Resampling uniformly in that index keeps fine regions fine and leaves
    // a span with two already-aligned endpoints exactly unchanged.
    auto position = [&](Z z) {
        const auto it = std::upper_bound(ref.begin(), ref.end(), z);
        const Z height = it == ref.end() ? s.nominal : *it - *(it - 1);
        return double(it - ref.begin() - 1) + double(z - *(it - 1)) / height;
    };
    plan.layers.resize(1);
    for (Z end : anchors) {
        const Z start = plan.layers.back();
        if (start == end)
            continue;
        const double a = position(start);
        const double span = position(end) - a;
        const Z count = std::clamp(Z(std::round(span)), ceil_div(end - start, s.max), (end - start) / s.min);
        if (Wide(plan.layers.size()) + count > max_layers)
            return failure("Alignment would require more than one million layers.");
        for (Z i = 1; i < count; ++i) {
            const double index = a + span * i / count;
            const size_t j = std::min(size_t(index), ref.size() - 1);
            const Z height = j + 1 == ref.size() ? s.nominal : ref[j + 1] - ref[j];
            const Wide preferred = std::llround(ref[j] + (index - double(j)) * height);
            // Leave enough space for every remaining layer, in both directions.
            const Wide remaining = count - i;
            const Wide lo = std::max(Wide(plan.layers.back()) + s.min, end - remaining * s.max);
            const Wide hi = std::min(Wide(plan.layers.back()) + s.max, end - remaining * s.min);
            plan.layers.push_back(Z(std::clamp(preferred, lo, hi)));
        }
        plan.layers.push_back(end);
    }
    if (Wide(plan.layers.size()) + (ref.end() - tail) > max_layers)
        return failure("Alignment would require more than one million layers.");
    plan.layers.insert(plan.layers.end(), tail, ref.end());
    plan.update_matches(surfaces);
    return plan;
}

std::vector<double> layer_height_profile(const Result &plan, Z nominal, double object_height_mm)
{
    if (!plan.error.empty() || plan.layers.empty() || nominal <= 0 ||
        !std::isfinite(object_height_mm) || object_height_mm <= 0.)
        return {};

    Z current = plan.layers.front();
    std::vector<double> profile{0., current / 1000.};
    for (size_t i = 0; i < plan.layers.size(); ++i) {
        const double z = plan.layers[i] / 1000.;
        if (z >= object_height_mm)
            break;
        const Z next = i + 1 < plan.layers.size() ? plan.layers[i + 1] - plan.layers[i] : nominal;
        if (next != current) {
            // The profile is linearly interpolated. A pair on each side of
            // the same Z makes a step without drifting into adjacent layers.
            profile.insert(profile.end(), {z, current / 1000., z, next / 1000.});
            current = next;
        }
    }
    profile.insert(profile.end(), {object_height_mm, current / 1000.});
    return profile;
}

} // namespace Slic3r::LayerAlignment
