#include "DistantColors.hpp"

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"
#include "Utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace libvgcode {

namespace {

// The side of the columns the vertices are sorted into, in mm.
constexpr float COLUMN_SIZE = 2.0f;
// Layers further apart than this, in mm, do not belong to the same stack.
constexpr float MAX_GAP = 1.0f;
// The mix of a vertex with too few layers in its column to tell.
constexpr uint16_t UNKNOWN = std::numeric_limits<uint16_t>::max();

// A stretch of a path inside one column.
struct Stretch
{
    // role and column
    uint64_t column{ 0 };
    // in 0.01 mm
    int32_t z{ 0 };
    uint8_t extruder_id{ 0 };
    uint8_t color_id{ 0 };
    float height{ 0.0f };
    uint32_t first_vertex{ 0 };

    bool same_path(const Stretch& other) const
    {
        return (column >> 48) == (other.column >> 48) && z == other.z && extruder_id == other.extruder_id && color_id == other.color_id;
    }
    bool same_stretch(const Stretch& other) const { return column == other.column && same_path(other); }
};

// Whether long lines of the role are looked for in the columns they cross without a vertex. They are for what
// shows from the side; the infill has far too many of them.
bool is_sampled_role(EGCodeExtrusionRole role)
{
    return role == EGCodeExtrusionRole::Perimeter || role == EGCodeExtrusionRole::ExternalPerimeter ||
           role == EGCodeExtrusionRole::OverhangPerimeter || role == EGCodeExtrusionRole::WipeTower;
}

Stretch stretch_at(const PathVertex& v, const Vec3& position, uint32_t id)
{
    const auto cell = [](float coord) {
        return static_cast<uint64_t>(static_cast<int64_t>(std::floor(coord / COLUMN_SIZE)) + (1 << 23)) & 0xffffff;
    };
    return { (static_cast<uint64_t>(v.role) << 48) | (cell(position[0]) << 24) | cell(position[1]),
             static_cast<int32_t>(std::lround(100.0f * v.position[2])), v.extruder_id, v.color_id, v.height, id };
}

// The filament of a column at one height: the one of most of its stretches. On the prime tower, where the
// filaments of a layer lie next to each other in an order that varies, each of them is a level of its own.
struct Level
{
    int32_t z{ 0 };
    uint8_t extruder_id{ 0 };
    uint8_t color_id{ 0 };
    float height{ 0.0f };

    bool same_filament(const Level& other) const { return extruder_id == other.extruder_id && color_id == other.color_id; }
};

} // namespace

void DistantColors::clear()
{
    std::vector<Mix>().swap(m_mixes);
    std::vector<uint16_t>().swap(m_mix_ids);
}

void DistantColors::build(const std::vector<PathVertex>& vertices)
{
    clear();

    std::vector<Stretch> stretches;
    // what the lines leave in the columns between their vertices, no vertex being drawn there
    std::vector<Stretch> samples;
    for (size_t i = 0; i < vertices.size(); ++i) {
        if (!vertices[i].is_extrusion())
            continue;
        const PathVertex& v = vertices[i];
        const Stretch stretch = stretch_at(v, v.position, static_cast<uint32_t>(i));
        if (i > 0 && is_sampled_role(v.role) && vertices[i - 1].is_extrusion() && !stretches.empty() && stretch.same_path(stretches.back())) {
            const Vec3& start = vertices[i - 1].position;
            const float dx = v.position[0] - start[0];
            const float dy = v.position[1] - start[1];
            const int steps = static_cast<int>(std::sqrt(dx * dx + dy * dy) / COLUMN_SIZE);
            for (int step = 1; step <= steps; ++step) {
                const float t = static_cast<float>(step) / static_cast<float>(steps + 1);
                samples.emplace_back(stretch_at(v, { start[0] + t * dx, start[1] + t * dy, v.position[2] }, 0));
            }
        }
        if (stretches.empty() || !stretch.same_stretch(stretches.back()))
            stretches.emplace_back(stretch);
    }
    const size_t drawn_count = stretches.size();
    stretches.insert(stretches.end(), samples.begin(), samples.end());
    std::vector<Stretch>().swap(samples);
    // back in vertex order at the end, one id per stretch, the samples last
    std::vector<uint32_t> order(stretches.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = static_cast<uint32_t>(i);
    std::sort(order.begin(), order.end(), [&stretches](uint32_t a, uint32_t b) {
        const Stretch& l = stretches[a];
        const Stretch& r = stretches[b];
        return std::tie(l.column, l.z, l.extruder_id, l.color_id, a) < std::tie(r.column, r.z, r.extruder_id, r.color_id, b);
    });

    std::vector<uint16_t> stretch_ids(stretches.size(), UNKNOWN);
    std::map<Mix, uint16_t> known_mixes;
    std::vector<Level> levels;
    std::vector<std::pair<size_t, size_t>> level_ranges;
    for (size_t begin = 0; begin < order.size();) {
        // the levels of one column
        levels.clear();
        level_ranges.clear();
        size_t end = begin;
        const uint64_t column = stretches[order[begin]].column;
        const bool tower = static_cast<EGCodeExtrusionRole>(column >> 48) == EGCodeExtrusionRole::WipeTower;
        while (end < order.size() && stretches[order[end]].column == column) {
            const size_t level_begin = end;
            const int32_t z = stretches[order[end]].z;
            size_t most = 0;
            Level level;
            while (end < order.size() && stretches[order[end]].column == column && stretches[order[end]].z == z) {
                const Stretch& first = stretches[order[end]];
                const size_t same_begin = end;
                while (end < order.size() && stretches[order[end]].column == column && stretches[order[end]].same_path(first))
                    ++end;
                if (end - same_begin > most) {
                    most = end - same_begin;
                    level = { z, first.extruder_id, first.color_id, first.height };
                }
                if (tower)
                    break;
            }
            levels.emplace_back(level);
            level_ranges.emplace_back(level_begin, end);
        }

        for (size_t i = 0; i < levels.size(); ++i) {
            // the levels around this one, up to the first gap
            size_t from = i;
            while (from > 0 && i - from < REACH && levels[from].z - levels[from - 1].z <= static_cast<int32_t>(100.0f * MAX_GAP))
                --from;
            size_t to = i;
            while (to + 1 < levels.size() && to - i < REACH && levels[to + 1].z - levels[to].z <= static_cast<int32_t>(100.0f * MAX_GAP))
                ++to;
            // too few to tell, as at a vertex in the middle of a straight wall that the other layers lack
            if (to - from + 1 < REACH / 2)
                continue;

            size_t changes = 0;
            for (size_t j = from + 1; j <= to; ++j)
                changes += levels[j].same_filament(levels[j - 1]) ? 0 : 1;

            uint16_t mix_id = 0;
            Mix mix;
            if (changes >= MIN_CHANGES) {
                std::map<std::pair<uint8_t, uint8_t>, float> weights;
                float total = 0.0f;
                for (size_t j = from; j <= to; ++j) {
                    // the ends of a full reach count half, so that it spans whole periods of 2, 4, 8 and 16 layers
                    const bool half = (j == from && i - from == REACH) || (j == to && to - i == REACH);
                    const float weight = (half ? 0.5f : 1.0f) * std::max(levels[j].height, 0.01f);
                    weights[{ levels[j].extruder_id, levels[j].color_id }] += weight;
                    total += weight;
                }
                for (const auto& [filament, weight] : weights) {
                    const int share = static_cast<int>(std::lround(static_cast<float>(SHARES) * weight / total));
                    if (share > 0)
                        mix.push_back({ filament.first, filament.second, static_cast<uint8_t>(share) });
                }
                const auto it = known_mixes.find(mix);
                if (it != known_mixes.end())
                    mix_id = it->second;
                else if (m_mixes.size() + 1 < UNKNOWN) {
                    m_mixes.emplace_back(mix);
                    mix_id = static_cast<uint16_t>(m_mixes.size());
                    known_mixes.emplace(mix, mix_id);
                }
            }

            for (size_t j = level_ranges[i].first; j < level_ranges[i].second; ++j) {
                // what is printed next to the mix in a filament that is not part of it keeps its color
                const Stretch& stretch = stretches[order[j]];
                const bool part = std::any_of(mix.begin(), mix.end(), [&stretch](const Part& p) {
                    return p.extruder_id == stretch.extruder_id && p.color_id == stretch.color_id;
                });
                stretch_ids[order[j]] = part ? mix_id : 0;
            }
        }
        begin = end;
    }

    if (m_mixes.empty())
        return;
    stretches.resize(drawn_count);

    // a stretch that could not tell follows the rest of its path
    for (size_t i = 1; i < stretches.size(); ++i) {
        if (stretch_ids[i] == UNKNOWN && stretches[i].same_path(stretches[i - 1]))
            stretch_ids[i] = stretch_ids[i - 1];
    }
    for (size_t i = stretches.size() - 1; i > 0; --i) {
        if (stretch_ids[i - 1] == UNKNOWN && stretches[i].same_path(stretches[i - 1]))
            stretch_ids[i - 1] = stretch_ids[i];
    }

    m_mix_ids.assign(vertices.size(), 0);
    for (size_t i = 0; i < stretches.size(); ++i) {
        if (stretch_ids[i] == 0 || stretch_ids[i] == UNKNOWN)
            continue;
        const size_t vertices_end = i + 1 < stretches.size() ? stretches[i + 1].first_vertex : vertices.size();
        for (size_t j = stretches[i].first_vertex; j < vertices_end; ++j) {
            if (vertices[j].is_extrusion())
                m_mix_ids[j] = stretch_ids[i];
        }
    }
}

const DistantColors::Mix* DistantColors::get_mix(size_t vertex_id) const
{
    if (vertex_id >= m_mix_ids.size() || m_mix_ids[vertex_id] == 0)
        return nullptr;
    return &m_mixes[m_mix_ids[vertex_id] - 1];
}

Color DistantColors::average(const Mix& mix, const std::function<Color(const Part&)>& color_of)
{
    // light adds up linearly, the components of a color go by its square root or so
    std::array<float, 3> sum = { 0.0f, 0.0f, 0.0f };
    float shares = 0.0f;
    for (const Part& part : mix) {
        const Color color = color_of(part);
        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] += static_cast<float>(part.share) * static_cast<float>(color[i]) * static_cast<float>(color[i]);
        shares += static_cast<float>(part.share);
    }
    Color ret = { 0, 0, 0 };
    if (shares > 0.0f) {
        for (size_t i = 0; i < sum.size(); ++i)
            ret[i] = static_cast<uint8_t>(std::min(std::lround(std::sqrt(sum[i] / shares)), 255L));
    }
    return ret;
}

size_t DistantColors::size_in_bytes_cpu() const
{
    size_t ret = STDVEC_MEMSIZE(m_mixes, Mix) + STDVEC_MEMSIZE(m_mix_ids, uint16_t);
    for (const Mix& mix : m_mixes)
        ret += STDVEC_MEMSIZE(mix, Part);
    return ret;
}

} // namespace libvgcode
