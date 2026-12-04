#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r {

// Reported physical slots only. Missing or stale reports never become matches.
struct LoadedFilament {
    std::string slot;
    std::string material;
    std::string color;
    int physical_extruder = -1;
};

struct ProductionMaterial {
    int filament = 0; // One-based project slot; it is not a printer slot.
    std::string material;
    std::string color;
};

using ProductionColorApproval = std::tuple<std::string, std::string, std::string>; // material, wanted, loaded

inline constexpr char production_stage_id_prefix[] = "tmt-";

struct ProductionPrinterLoad {
    size_t jobs = 0;
    bool busy = false;

    size_t queued_stages() const { return jobs + size_t(busy); }
    bool can_start_now() const { return queued_stages() == 0; }
    bool can_give_up_job() const { return jobs > 1; }
};

// Give each job one existing bed. Reserve its own source bed first so an
// unrelated job cannot take that bed while another empty bed is available.
inline std::vector<int> production_job_plates(const std::vector<std::vector<int>>& sources,
                                             const std::map<int, size_t>& occupants)
{
    std::map<int, size_t> moving;
    for (const auto& job : sources)
        for (int plate : job) ++moving[plate];
    std::set<int> available;
    for (const auto& [plate, count] : occupants)
        if (moving[plate] == count) available.insert(plate);
    std::vector<int> result(sources.size(), -1);
    for (size_t i = 0; i < sources.size(); ++i)
        for (int plate : sources[i])
            if (available.erase(plate)) {
                result[i] = plate;
                break;
            }
    for (int& plate : result) {
        if (plate >= 0 || available.empty()) continue;
        plate = *available.begin();
        available.erase(available.begin());
    }
    return result;
}

inline std::string production_material_name(std::string value)
{
    const auto space = [](unsigned char ch) { return std::isspace(ch) != 0; };
    value.erase(value.begin(), std::find_if_not(value.begin(), value.end(), space));
    value.erase(std::find_if_not(value.rbegin(), value.rend(), space).base(), value.end());
    for (char& ch : value) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return value;
}

inline std::optional<std::string> production_color(std::string value)
{
    if (!value.empty() && value.front() == '#') value.erase(0, 1);
    if (value.size() != 6 && value.size() != 8) return std::nullopt;
    for (char& ch : value) {
        if (!std::isxdigit(static_cast<unsigned char>(ch))) return std::nullopt;
        ch = char(std::toupper(static_cast<unsigned char>(ch)));
    }
    // Transparent/unknown vendor colors are not opaque loaded colors.
    if (value.size() == 8 && value.substr(6) != "FF") return std::nullopt;
    return "#" + value.substr(0, 6);
}

inline std::array<double, 3> production_color_lab(const std::string& color)
{
    std::array<double, 3> rgb{};
    for (size_t i = 0; i < rgb.size(); ++i) {
        double value = double(std::stoul(color.substr(1 + 2 * i, 2), nullptr, 16)) / 255.;
        rgb[i] = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    }
    const auto f = [](double value) {
        return value > 216. / 24389. ? std::cbrt(value) : value * (841. / 108.) + 4. / 29.;
    };
    const double x = f((0.4124564 * rgb[0] + 0.3575761 * rgb[1] + 0.1804375 * rgb[2]) / 0.95047);
    const double y = f(0.2126729 * rgb[0] + 0.7151522 * rgb[1] + 0.0721750 * rgb[2]);
    const double z = f((0.0193339 * rgb[0] + 0.1191920 * rgb[1] + 0.9503041 * rgb[2]) / 1.08883);
    return {116. * y - 16., 500. * (x - y), 200. * (y - z)};
}

struct ProductionFilamentMatch {
    int filament = 0;
    std::string slot;
    std::string material;
    std::string wanted_color;
    std::string loaded_color;
    double distance = 0.;
    bool approved = false;
    int physical_extruder = -1;
};

// Minimum-cost one-to-one assignment. A single loaded spool cannot satisfy two
// distinct project slots implicitly. Only nearby colors are suggested
// automatically, and any explicitly approved shade still requires the same material.
inline std::optional<std::vector<ProductionFilamentMatch>> match_production_filaments(
    const std::vector<ProductionMaterial>& wanted, const std::vector<LoadedFilament>& loaded,
    const std::set<ProductionColorApproval>& approvals = {}, bool propose_colors = false)
{
    const size_t n = wanted.size(), m = loaded.size();
    if (n == 0 || n > m || n > 64 || m > 128) return std::nullopt;
    std::set<int> source_slots;
    std::set<std::string> physical_slots;
    for (const auto& item : wanted)
        if (item.filament <= 0 || !source_slots.insert(item.filament).second) return std::nullopt;
    for (const auto& item : loaded)
        if (item.slot.empty() || !physical_slots.insert(item.slot).second) return std::nullopt;
    constexpr double forbidden = 1e9;
    std::vector<std::vector<double>> costs(n, std::vector<double>(m, forbidden));
    std::vector<std::vector<ProductionFilamentMatch>> matches(n, std::vector<ProductionFilamentMatch>(m));
    for (size_t i = 0; i < n; ++i) {
        const auto material = production_material_name(wanted[i].material);
        const auto color = production_color(wanted[i].color);
        if (material.empty() || !color) return std::nullopt;
        const auto lab = production_color_lab(*color);
        for (size_t j = 0; j < m; ++j) {
            if (production_material_name(loaded[j].material) != material) continue;
            const auto candidate = production_color(loaded[j].color);
            if (!candidate) continue;
            const auto other = production_color_lab(*candidate);
            double square = 0.;
            for (size_t k = 0; k < lab.size(); ++k) square += std::pow(lab[k] - other[k], 2);
            const double distance = std::sqrt(square);
            const bool exact = *color == *candidate;
            const bool approved = exact || approvals.count({material, *color, *candidate}) != 0;
            if (!approved && (!propose_colors || distance > 18.)) continue;
            // Exact colors precede approved shades, which precede new proposals.
            // Each penalty outweighs all lower-priority costs on a full 64-slot plate.
            costs[i][j] = distance + (exact ? 0. : 100000.) + (approved ? 0. : 10000000.);
            matches[i][j] = {wanted[i].filament, loaded[j].slot, material, *color, *candidate, distance, approved, loaded[j].physical_extruder};
        }
    }
    // Rectangular Hungarian assignment, O(n*n*m), bounded above by the slot limits.
    std::vector<double> u(n + 1), v(m + 1);
    std::vector<size_t> p(m + 1), way(m + 1);
    for (size_t i = 1; i <= n; ++i) {
        p[0] = i;
        size_t j0 = 0;
        std::vector<double> best(m + 1, forbidden);
        std::vector<bool> used(m + 1, false);
        do {
            used[j0] = true;
            const size_t i0 = p[j0];
            double delta = forbidden;
            size_t j1 = 0;
            for (size_t j = 1; j <= m; ++j) if (!used[j]) {
                const double cost = costs[i0 - 1][j - 1] - u[i0] - v[j];
                if (cost < best[j]) { best[j] = cost; way[j] = j0; }
                if (best[j] < delta) { delta = best[j]; j1 = j; }
            }
            if (j1 == 0 || delta >= forbidden / 2.) return std::nullopt;
            for (size_t j = 0; j <= m; ++j) {
                if (used[j]) { u[p[j]] += delta; v[j] -= delta; }
                else best[j] -= delta;
            }
            j0 = j1;
        } while (p[j0] != 0);
        do { const size_t j1 = way[j0]; p[j0] = p[j1]; j0 = j1; } while (j0 != 0);
    }
    std::vector<ProductionFilamentMatch> result(n);
    for (size_t j = 1; j <= m; ++j) if (p[j] != 0) {
        if (costs[p[j] - 1][j - 1] >= forbidden / 2.) return std::nullopt;
        result[p[j] - 1] = matches[p[j] - 1][j - 1];
    }
    return result;
}

} // namespace Slic3r
