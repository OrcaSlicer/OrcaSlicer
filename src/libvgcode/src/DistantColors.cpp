// ORCA: not part of upstream libvgcode, see DistantColors.hpp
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
// A mix alternates as finely as its ratio allows, so at every change one of the two filaments has just had, or gets, a
// layer, or two where the layer height varies. Stripes wider than that are meant to be seen.
constexpr size_t MAX_SHORT_RUN = 2;
// The mix of a vertex whose column does not tell: it has too few layers, or other parts of the print in it.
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
    // counts the gaps between extrusions up to this one
    uint32_t path{ 0 };

    bool same_filament(const Stretch& other) const { return extruder_id == other.extruder_id && color_id == other.color_id; }
    bool same_path(const Stretch& other) const
    {
        return path == other.path && (column >> 48) == (other.column >> 48) && z == other.z && same_filament(other);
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

// The axes of the columns, which stand upright on the layers.
struct ColumnAxes
{
    explicit ColumnAxes(const Vec3& layer_up)
        : x(normalize(cross(std::abs(layer_up[1]) > 0.9f ? Vec3{ 1.0f, 0.0f, 0.0f } : Vec3{ 0.0f, 1.0f, 0.0f }, layer_up))),
          y(cross(layer_up, x)), up(layer_up) {}
    Vec3 place(const Vec3& position) const { return { dot(position, x), dot(position, y), dot(position, up) }; }

    Vec3 x;
    Vec3 y;
    Vec3 up;
};

// position: that of the vertex, or of a point of the line that ends there, along the axes of the columns
Stretch stretch_at(const PathVertex& v, const Vec3& position, int32_t z, uint32_t id, uint32_t path)
{
    const auto cell = [](float coord) {
        return static_cast<uint64_t>(static_cast<int64_t>(std::floor(coord / COLUMN_SIZE)) + (1 << 23)) & 0xffffff;
    };
    return { (static_cast<uint64_t>(v.role) << 48) | (cell(position[0]) << 24) | cell(position[1]),
             z, v.extruder_id, v.color_id, v.height, id, path };
}

// The filaments of a column at one height. On the prime tower, where the filaments of a layer lie next to each other in
// an order that varies, each of them is a level of its own.
struct Level
{
    int32_t z{ 0 };
    float height{ 0.0f };
    // one bit for each, in the order the column has them
    uint64_t filaments{ 0 };
    // the stretches of the level
    size_t begin{ 0 };
    size_t end{ 0 };
};

// The filaments that take turns with the given one over the levels from first to last, itself included. A mix prints each
// layer in one filament, so those that share a level are in parts of the print that lie side by side, as where a
// painted area borders on the mix. What is seen in most levels goes first.
uint64_t find_partners(const std::vector<Level>& levels, size_t first, size_t last, uint64_t filament, std::vector<std::pair<size_t, uint64_t>>& counts)
{
    uint64_t others = 0;
    for (size_t i = first; i <= last; ++i)
        others |= levels[i].filaments;
    others &= ~filament;
    counts.clear();
    for (; others != 0; others &= others - 1) {
        const uint64_t other = others & (~others + 1);
        size_t count = 0;
        for (size_t i = first; i <= last; ++i)
            count += (levels[i].filaments & other) != 0 ? 1 : 0;
        counts.emplace_back(count, other);
    }
    std::sort(counts.begin(), counts.end(), [](const auto& l, const auto& r) { return l.first != r.first ? l.first > r.first : l.second < r.second; });
    uint64_t partners = filament;
    for (const auto& [count, other] : counts) {
        bool shared = false;
        for (size_t i = first; i <= last && !shared; ++i)
            shared = (levels[i].filaments & other) != 0 && (levels[i].filaments & partners) != 0;
        if (!shared)
            partners |= other;
    }
    return partners;
}

} // namespace

void DistantColors::clear()
{
    std::vector<Mix>().swap(m_mixes);
    std::vector<uint16_t>().swap(m_mix_ids);
}

void DistantColors::build(const std::vector<PathVertex>& vertices, const Vec3& layer_up)
{
    clear();

    std::vector<Stretch> stretches;
    // what the lines leave in the columns between their vertices, no vertex being drawn there
    std::vector<Stretch> samples;
    std::vector<float> crossings;
    uint32_t path = 0;
    const PathVertex* last_extrusion = nullptr;
    const ColumnAxes axes(layer_up);
    // the heights count from the first extrusion, so that they are whole layers apart: the vertices of a tilted layer are
    // not at quite the same one, and must not be rounded to two
    float first_height = 0.0f;
    for (size_t i = 0; i < vertices.size(); ++i) {
        if (!vertices[i].is_extrusion())
            continue;
        const PathVertex& v = vertices[i];
        // a path starts where the last one ended, unless the nozzle traveled in between
        if (last_extrusion != nullptr && !vertices[i - 1].is_extrusion() && last_extrusion->position != v.position)
            ++path;
        const Vec3 position = axes.place(v.position);
        if (last_extrusion == nullptr)
            first_height = position[2];
        last_extrusion = &v;
        const int32_t z = static_cast<int32_t>(std::lround(100.0f * (position[2] - first_height)));
        const Stretch stretch = stretch_at(v, position, z, static_cast<uint32_t>(i), path);
        if (i > 0 && is_sampled_role(v.role) && vertices[i - 1].is_extrusion() && !stretches.empty() && stretch.same_path(stretches.back())) {
            for_each_cell_between<2>(axes.place(vertices[i - 1].position), position, { 0.0f, 0.0f, 0.0f }, { COLUMN_SIZE, COLUMN_SIZE, 0.0f },
                crossings, [&samples, &v, z, path](const Vec3& crossed) { samples.emplace_back(stretch_at(v, crossed, z, 0, path)); });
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
    // the mixes found where parts of the print in other filaments lie side by side, for paths that are nowhere else
    std::vector<uint16_t> border_ids(stretches.size(), 0);
    std::map<Mix, uint16_t> known_mixes;
    std::vector<Level> levels;
    // extruder and color of the filaments of a column
    std::vector<std::pair<uint8_t, uint8_t>> filaments;
    std::vector<std::pair<size_t, uint64_t>> counts;
    // how many levels in a row, this one included, have the filament of a level
    std::vector<size_t> run_lengths;
    // whether a filament of a level has another color than before, as after a color change
    std::vector<bool> recolored;
    for (size_t begin = 0; begin < order.size();) {
        // the levels of one column
        levels.clear();
        filaments.clear();
        recolored.clear();
        std::map<uint8_t, uint8_t> last_colors;
        size_t end = begin;
        const uint64_t column = stretches[order[begin]].column;
        const bool tower = static_cast<EGCodeExtrusionRole>(column >> 48) == EGCodeExtrusionRole::WipeTower;
        const auto filament_bit = [&filaments](const Stretch& stretch) {
            const std::pair<uint8_t, uint8_t> filament(stretch.extruder_id, stretch.color_id);
            const size_t id = std::find(filaments.begin(), filaments.end(), filament) - filaments.begin();
            if (id == filaments.size())
                filaments.emplace_back(filament);
            // no column has more than 64; the rest would keep their own colors
            return id < 64 ? uint64_t(1) << id : uint64_t(0);
        };
        while (end < order.size() && stretches[order[end]].column == column) {
            const Stretch& first = stretches[order[end]];
            Level level{ first.z, first.height, 0, end, end };
            bool new_color = false;
            for (; end < order.size(); ++end) {
                const Stretch& stretch = stretches[order[end]];
                if (stretch.column != column || stretch.z != level.z || (tower && !stretch.same_filament(first)))
                    break;
                if (end > level.begin && stretch.same_filament(stretches[order[end - 1]]))
                    continue;
                level.filaments |= filament_bit(stretch);
                const auto [last, first_time] = last_colors.emplace(stretch.extruder_id, stretch.color_id);
                new_color |= !first_time && last->second != stretch.color_id;
                last->second = stretch.color_id;
            }
            level.end = end;
            levels.emplace_back(level);
            recolored.emplace_back(new_color);
        }

        // whether a level and the next one belong to the same stack
        const auto stacked = [&levels, &recolored](size_t i) {
            return i + 1 < levels.size() && !recolored[i + 1] && levels[i + 1].z - levels[i].z <= static_cast<int32_t>(100.0f * MAX_GAP);
        };

        // The mix a filament of a level is part of, and whether another part of the print is right beside it.
        const auto find_mix = [&](size_t i, uint64_t filament) -> std::pair<uint16_t, bool> {
            // the levels around this one, as far as it takes to tell the long runs of one filament within the reach
            size_t first = i;
            while (first > 0 && i - first < 2 * REACH && stacked(first - 1))
                --first;
            size_t last = i;
            while (last - i < 2 * REACH && stacked(last))
                ++last;
            // one of them to a level, up to where there is none
            const uint64_t partners = filaments.size() == 1 ? filament : find_partners(levels, first, last, filament, counts);
            const auto filament_at = [&levels, partners](size_t j) { return levels[j].filaments & partners; };
            bool border = false;
            for (size_t j = std::max(first, i - std::min(i, REACH)); j <= std::min(last, i + REACH); ++j)
                border |= (levels[j].filaments & ~partners) != 0;
            for (size_t j = i; j > first; --j) {
                if (filament_at(j - 1) == 0)
                    first = j;
            }
            for (size_t j = i; j < last; ++j) {
                if (filament_at(j + 1) == 0)
                    last = j;
            }

            run_lengths.assign(last - first + 1, 0);
            for (size_t j = first; j <= last;) {
                const size_t run_begin = j++;
                while (j <= last && filament_at(j) == filament_at(run_begin))
                    ++j;
                std::fill(run_lengths.begin() + (run_begin - first), run_lengths.begin() + (j - first), j - run_begin);
            }
            const auto run_length = [&run_lengths, first](size_t j) { return run_lengths[j - first]; };
            // too long a run of one filament to be part of a mix
            const auto solid = [&run_length](size_t j) { return run_length(j) >= REACH; };

            // A filament that only starts or ends the levels, and does not come back, takes no turns: the print goes on
            // in it, or it is another part that reaches over this one.
            size_t mix_first = first;
            size_t mix_last = last;
            const auto only_run = [&filament_at, &mix_first, &mix_last](size_t run_begin, size_t run_end) {
                for (size_t j = mix_first; j <= mix_last; ++j) {
                    if ((j < run_begin || j > run_end) && filament_at(j) == filament_at(run_begin))
                        return false;
                }
                return true;
            };
            while (mix_first < mix_last) {
                const size_t first_run_end = mix_first + run_length(mix_first) - 1;
                const size_t last_run_begin = mix_last + 1 - run_length(mix_last);
                // all of it in one filament
                if (first_run_end >= mix_last)
                    break;
                if (only_run(last_run_begin, mix_last))
                    (i >= last_run_begin ? mix_first : mix_last) = i >= last_run_begin ? last_run_begin : last_run_begin - 1;
                else if (only_run(mix_first, first_run_end))
                    (i <= first_run_end ? mix_last : mix_first) = i <= first_run_end ? first_run_end : first_run_end + 1;
                else
                    break;
            }

            // the levels to average, up to the first gap or to where the print goes on in one filament
            size_t from = i;
            while (from > mix_first && i - from < REACH && !solid(from - 1))
                --from;
            size_t to = i;
            while (to < mix_last && to - i < REACH && !solid(to + 1))
                ++to;
            // too few to tell, as at a vertex in the middle of a straight wall that the other layers lack
            const bool next_to_solid = (from > first && solid(from - 1)) || (to < last && solid(to + 1));
            if (to - from + 1 < REACH / 2 && !solid(i) && !next_to_solid)
                return { UNKNOWN, border };

            size_t changes = 0;
            for (size_t j = from + 1; !solid(i) && j <= to; ++j)
                changes += filament_at(j) != filament_at(j - 1) && std::min(run_length(j), run_length(j - 1)) <= MAX_SHORT_RUN ? 1 : 0;
            if (changes < MIN_CHANGES)
                return { uint16_t(0), border };

            std::map<std::pair<uint8_t, uint8_t>, float> weights;
            float total = 0.0f;
            for (size_t j = from; j <= to; ++j) {
                // the ends of a full reach count half, so that it spans whole periods of 2, 4, 8 and 16 layers
                const bool half = (j == from && i - from == REACH) || (j == to && to - i == REACH);
                const float weight = (half ? 0.5f : 1.0f) * std::max(levels[j].height, 0.01f);
                size_t id = 0;
                while ((filament_at(j) >> id) != 1)
                    ++id;
                weights[filaments[id]] += weight;
                total += weight;
            }
            Mix mix;
            for (const auto& [part, weight] : weights) {
                const int share = static_cast<int>(std::lround(static_cast<float>(SHARES) * weight / total));
                if (share > 0)
                    mix.push_back({ part.first, part.second, static_cast<uint8_t>(share) });
            }
            const auto it = known_mixes.find(mix);
            if (it != known_mixes.end())
                return { it->second, border };
            if (m_mixes.size() + 1 >= UNKNOWN)
                return { uint16_t(0), border };
            m_mixes.emplace_back(mix);
            const uint16_t mix_id = static_cast<uint16_t>(m_mixes.size());
            known_mixes.emplace(mix, mix_id);
            return { mix_id, border };
        };

        for (size_t i = 0; i < levels.size(); ++i) {
            for (size_t j = levels[i].begin; j < levels[i].end;) {
                const Stretch& stretch = stretches[order[j]];
                const uint64_t filament = filament_bit(stretch);
                const auto [mix_id, border] = filament != 0 ? find_mix(i, filament) : std::pair<uint16_t, bool>(uint16_t(0), false);
                for (; j < levels[i].end && stretches[order[j]].same_filament(stretch); ++j) {
                    // beside another part of the print, the rest of the path tells better which of them it is in
                    stretch_ids[order[j]] = border ? UNKNOWN : mix_id;
                    border_ids[order[j]] = border && mix_id != UNKNOWN ? mix_id : 0;
                }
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
        const uint16_t mix_id = stretch_ids[i] == UNKNOWN ? border_ids[i] : stretch_ids[i];
        if (mix_id == 0)
            continue;
        const size_t vertices_end = i + 1 < stretches.size() ? stretches[i + 1].first_vertex : vertices.size();
        for (size_t j = stretches[i].first_vertex; j < vertices_end; ++j) {
            if (vertices[j].is_extrusion())
                m_mix_ids[j] = mix_id;
        }
    }
}

const DistantColors::Mix* DistantColors::get_mix(size_t vertex_id) const
{
    if (vertex_id >= m_mix_ids.size() || m_mix_ids[vertex_id] == 0)
        return nullptr;
    return &m_mixes[m_mix_ids[vertex_id] - 1];
}

Color DistantColors::average(const Mix& mix, const std::function<ColorWithAlpha(const Part&)>& color_of)
{
    // light adds up linearly, the components of a color go by its square root or so
    std::array<float, 3> sum = { 0.0f, 0.0f, 0.0f };
    float weights = 0.0f;
    for (const Part& part : mix) {
        const ColorWithAlpha color = color_of(part);
        // a part shows as much of its color as it is opaque; at least a bit, for a mix of clear parts to have a color
        const float weight = static_cast<float>(part.share) * static_cast<float>(std::max<uint8_t>(color[3], 1));
        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] += weight * static_cast<float>(color[i]) * static_cast<float>(color[i]);
        weights += weight;
    }
    Color ret = { 0, 0, 0 };
    if (weights > 0.0f) {
        for (size_t i = 0; i < sum.size(); ++i)
            ret[i] = static_cast<uint8_t>(std::min(std::lround(std::sqrt(sum[i] / weights)), 255L));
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
