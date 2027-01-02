///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "Utils.hpp"

#include <assert.h>
#include <cmath>
#include "../include/Types.hpp"
#include "../include/PathVertex.hpp"
#include <vector>
#include <cstdint>
#include <algorithm>
#include <cstddef>
#include <numeric>
#include <utility>

namespace libvgcode {

void add_vertex(const Vec3& position, const Vec3& normal, std::vector<float>& vertices)
{
    vertices.emplace_back(position[0]);
    vertices.emplace_back(position[1]);
    vertices.emplace_back(position[2]);
    vertices.emplace_back(normal[0]);
    vertices.emplace_back(normal[1]);
    vertices.emplace_back(normal[2]);
}

void add_triangle(uint16_t v1, uint16_t v2, uint16_t v3, std::vector<uint16_t>& indices)
{
    indices.emplace_back(v1);
    indices.emplace_back(v2);
    indices.emplace_back(v3);
}

Vec3 normalize(const Vec3& v)
{
    const float length = std::sqrt(dot(v, v));
    assert(length > 0.0f);
    const float inv_length = 1.0f / length;
    return { v[0] * inv_length, v[1] * inv_length, v[2] * inv_length };
}

float dot(const Vec3& v1, const Vec3& v2)
{
    return v1[0] * v2[0] + v1[1] * v2[1] + v1[2] * v2[2];
}

Vec3 cross(const Vec3& v1, const Vec3& v2)
{
    return { v1[1] * v2[2] - v1[2] * v2[1], v1[2] * v2[0] - v1[0] * v2[2], v1[0] * v2[1] - v1[1] * v2[0] };
}

float length(const Vec3& v)
{
    return std::sqrt(dot(v, v));
}

bool operator == (const Vec3& v1, const Vec3& v2) {
    return v1[0] == v2[0] && v1[1] == v2[1] && v1[2] == v2[2];
}

bool operator != (const Vec3& v1, const Vec3& v2) {
    return v1[0] != v2[0] || v1[1] != v2[1] || v1[2] != v2[2];
}

Vec3 operator + (const Vec3& v1, const Vec3& v2) {
    return { v1[0] + v2[0], v1[1] + v2[1], v1[2] + v2[2] };
}

Vec3 operator - (const Vec3& v1, const Vec3& v2) {
    return { v1[0] - v2[0], v1[1] - v2[1], v1[2] - v2[2] };
}

Vec3 operator * (float f, const Vec3& v) {
    return { f * v[0], f * v[1], f * v[2] };
}

Vec3 drawn_position(const PathVertex& v, const Vec3& layer_up)
{
    return v.type == EMoveType::Extrude ? v.position - (0.5f * v.height) * layer_up : v.position;
}

// the roles that lie under a skin or between walls, never seen from outside the print
static bool is_hidden_in_shell(EGCodeExtrusionRole role)
{
    return role == EGCodeExtrusionRole::InternalInfill ||
           role == EGCodeExtrusionRole::SolidInfill ||
           role == EGCodeExtrusionRole::SubTopSolidInfill ||
           role == EGCodeExtrusionRole::InternalBridgeInfill ||
           role == EGCodeExtrusionRole::GapFill;
}

bool keep_in_reduced_set(EReducedDetailMode mode, bool hide_infill, const PathVertex& v, bool end_layer)
{
    if (end_layer)
        return true;
    switch (mode) {
    // the caller draws the print itself, which stands in for neither the supports nor the travels
    case EReducedDetailMode::EndLayersOnly: return v.is_travel() || (v.is_extrusion() && is_support(v.role));
    case EReducedDetailMode::ShellOnly:     return v.is_option() || !v.is_extrusion() || !hide_infill || !is_hidden_in_shell(v.role);
    default:                                return false;
    }
}

std::size_t weighted_median_index(const std::vector<std::pair<float, float>>& samples)
{
    std::vector<std::size_t> order(samples.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::stable_sort(order.begin(), order.end(), [&samples](std::size_t a, std::size_t b) { return samples[a].first < samples[b].first; });
    double total = 0.0;
    for (const std::pair<float, float>& sample : samples)
        total += std::max(sample.second, 0.0f);
    if (total <= 0.0)
        return order.empty() ? samples.size() : order[order.size() / 2];
    double sum = 0.0;
    for (std::size_t id : order) {
        sum += std::max(samples[id].second, 0.0f);
        if (sum >= 0.5 * total)
            return id;
    }
    return order.back();
}

} // namespace libvgcode
