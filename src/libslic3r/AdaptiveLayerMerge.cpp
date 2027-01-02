#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#include "Polygon.hpp"
#include "ExPolygon.hpp"
#include "Surface.hpp"
// Adapted from BambuStudio, AGPL-3.0, commit 56a57d00a591360cf41bf21383915ee5bf357be5.
#include "AdaptiveLayerMerge.hpp"

#include "ClipperUtils.hpp"
#include "Layer.hpp"
#include "NozzleInventory.hpp"
#include "PrintConfig.hpp"
#include "Print.hpp"
#include "Slicing.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace Slic3r {

LayerHeightTools::LayerHeightTools(const PrintConfig &config)
    : config(config), m_assigns_tools(config.filament_map_mode == fmmManual || config.filament_map_mode == fmmNozzleManual)
{}

LayerHeightTools::LayerHeightTools(const Print &print)
    : config(print.config()), m_assigns_tools(print.filament_map_assigns_tools())
{}

int LayerHeightTools::nozzle_index(unsigned int filament) const
{
    return nozzle_index_for_filament(config, int(filament), m_assigns_tools);
}

double LayerHeightTools::diameter(unsigned int filament) const
{
    return nozzle_diameter_for_filament(config, int(filament), m_assigns_tools);
}

// Nozzle inventory rows omit empty slots. Heights are indexed by physical slot.
template<class Visitor>
static void visit_height_slots(const LayerHeightTools &tools, unsigned int filament, Visitor visit, bool honor_assignment = true)
{
    const PrintConfig &config = tools.config;
    if (config.handle_hotend_as_extruder.value && filament > 0) {
        const auto &map = config.filament_nozzle_map.values;
        const auto &diameters = config.extruder_nozzle_diameter.values;
        if (honor_assignment && config.filament_map_mode == fmmNozzleManual &&
            filament <= map.size() && map[filament - 1] >= 0) {
            visit(size_t(map[filament - 1]));
            return;
        }
        const double diameter = tools.diameter(filament);
        const auto &statuses = config.extruder_nozzle_status.values;
        const auto &slots = config.extruder_nozzle_slot.values;
        const auto &volumes = config.extruder_nozzle_volume_type.values;
        const auto &assigned = config.filament_volume_map.values;
        const bool thick_filament = !config.filament_diameter.values.empty() && config.filament_diameter.get_at(filament - 1) > 2.5;
        bool found = false;
        for (size_t row = 0; row < diameters.size(); ++row) {
            const int slot = slots.size() == diameters.size() ? slots[row] : int(row);
            if (slot < 0 || diameters[row] <= 0. || std::abs(diameters[row] - diameter) > EPSILON ||
                (statuses.size() == diameters.size() && statuses[row] != int(NozzleSlotStatus::Normal)))
                continue;
            if (row < volumes.size() && ((volumes[row] == nvtTPU285) != thick_filament ||
                ((config.multi_nozzle_diameter_mode.value || config.filament_map_mode == fmmManual || config.filament_map_mode == fmmNozzleManual) && filament <= assigned.size() &&
                 assigned[filament - 1] != nvtHybrid && assigned[filament - 1] != volumes[row])))
                continue;
            found = true;
            if (!visit(size_t(slot)))
                return;
        }
        if (found || (!honor_assignment && !diameters.empty()))
            return;
    }
    visit(filament == 0 ? 0 : size_t(tools.nozzle_index(filament) - 1));
}

std::vector<int> compatible_rack_height_slots(const PrintConfig &config, unsigned int filament)
{
    std::vector<int> slots;
    if (!config.handle_hotend_as_extruder.value || config.extruder_nozzle_diameter.values.empty())
        return slots;
    visit_height_slots(config, filament, [&](size_t slot) { slots.push_back(int(slot)); return true; }, false);
    return slots;
}

static size_t layer_height_slot(const LayerHeightTools &tools, unsigned int filament)
{
    size_t slot = 0;
    visit_height_slots(tools, filament, [&](size_t candidate) { slot = candidate; return false; });
    return slot;
}

void ExtruderLayerHeightRemapper::reset(const std::vector<double> &diameters, const std::vector<double> &heights)
{
    m_diameters = diameters;
    m_last_diameters = diameters;
    m_heights = heights;
}

std::vector<double> ExtruderLayerHeightRemapper::remap(const std::vector<double> &diameters,
                                                     const std::vector<double> &heights)
{
    if (m_diameters.size() != diameters.size() || heights.empty()) {
        reset(diameters, heights);
        return heights;
    }
    if (m_heights != heights) {
        // A process edit establishes a new association with the last observed layout.
        m_diameters = m_last_diameters;
        m_heights = heights;
    }
    m_last_diameters = diameters;
    const size_t count = diameters.size();
    std::vector<size_t> source(count, count);
    std::vector<bool> used(count, false);
    const auto matches = [&](size_t old_slot, size_t new_slot) {
        return std::isfinite(m_diameters[old_slot]) && std::isfinite(diameters[new_slot]) &&
               m_diameters[old_slot] > 0. && diameters[new_slot] > 0. &&
               std::abs(m_diameters[old_slot] - diameters[new_slot]) < 1e-3;
    };
    // Preserve distinct heights of equal-size tools that did not move.
    for (size_t slot = 0; slot < count; ++slot)
        if (matches(slot, slot)) {
            source[slot] = slot;
            used[slot] = true;
        }
    for (size_t slot = 0; slot < count; ++slot) {
        if (source[slot] != count)
            continue;
        for (size_t old_slot = 0; old_slot < count; ++old_slot)
            if (!used[old_slot] && matches(old_slot, slot)) {
                source[slot] = old_slot;
                used[old_slot] = true;
                break;
            }
        if (source[slot] == count)
            return heights; // A partial manual swap or a different installed set; do not guess heights.
    }
    const auto height_at = [&](size_t slot) { return heights[slot < heights.size() ? slot : 0]; };
    std::vector<double> mapped = heights;
    mapped.resize(std::max(count, heights.size()), heights.front());
    bool changed = false;
    for (size_t slot = 0; slot < count; ++slot) {
        mapped[slot] = height_at(source[slot]);
        changed |= mapped[slot] != height_at(slot);
    }
    // Preserve compact/broadcast vectors, including the disabled {0} default, when unchanged.
    if (!changed)
        mapped = heights;
    reset(diameters, mapped);
    return mapped;
}

bool has_extruder_layer_heights(const PrintConfig &config)
{
    return std::any_of(config.extruder_layer_height.values.begin(), config.extruder_layer_height.values.end(),
                       [](double height) { return height > 0.; });
}

// A single used diameter keeps the ordinary process layer height.
double mixed_layer_reference_nozzle(const LayerHeightTools &tools, const std::vector<unsigned int> &used_filaments)
{
    double smallest = std::numeric_limits<double>::max();
    double largest = 0.;
    for (unsigned int filament : used_filaments) {
        const double diameter = tools.diameter(filament + 1);
        if (std::isfinite(diameter) && diameter > EPSILON) {
            smallest = std::min(smallest, diameter);
            largest = std::max(largest, diameter);
        }
    }
    return largest - smallest > EPSILON ? smallest : 0.;
}

bool has_extruder_layer_heights(const LayerHeightTools &tools, const std::vector<unsigned int> &used_filaments)
{
    const PrintConfig &config = tools.config;
    if (!config.multi_nozzle_diameter_mode.value && mixed_layer_reference_nozzle(tools, used_filaments) > 0.)
        return true;
    return std::any_of(used_filaments.begin(), used_filaments.end(), [&](unsigned int filament) {
        bool explicit_height = false;
        visit_height_slots(tools, filament + 1, [&](size_t slot) {
            explicit_height = !config.extruder_layer_height.values.empty() && config.extruder_layer_height.get_at(slot) > 0.;
            return !explicit_height;
        });
        return explicit_height;
    });
}

bool has_extruder_layer_heights(const PrintObject &object)
{
    return object.slicing_parameters().use_extruder_layer_heights;
}

bool independent_support_layers(const PrintConfig &config, const SlicingParameters &params)
{
    return config.independent_support_layer_height.value || params.use_extruder_layer_heights;
}

// Decimal diameters such as 0.6 / 0.4 can land one ULP below a half-integer.
// Use the same tie-breaking for the reference grid and for each nozzle's band.
static double rounded_nozzle_ratio(double diameter, double reference)
{
    return std::max(1., std::round(std::nextafter(diameter / reference, std::numeric_limits<double>::infinity())));
}

static double slot_layer_height(size_t extruder, const LayerHeightTools &tools, unsigned int filament, double fallback, double automatic_reference_nozzle)
{
    const PrintConfig &config = tools.config;
    const auto &heights = config.extruder_layer_height.values;
    const double height = heights.empty() ? 0. : config.extruder_layer_height.get_at(extruder);
    if (height != 0. || fallback <= 0. || automatic_reference_nozzle <= 0. || filament == 0)
        return height == 0. ? fallback : height;
    const double diameter = tools.diameter(filament);
    // The primary diameter defines the preset grid on a rack. On independent
    // toolheads slot zero may be unused, so subdivide only as far as the finest
    // participating nozzle needs to stay inside its printable window.
    const double subdivision = config.multi_nozzle_diameter_mode.value ?
        rounded_nozzle_ratio(config.nozzle_diameter.get_at(0), automatic_reference_nozzle) :
        std::max(1., std::ceil((fallback - EPSILON) / adaptive_layer_height_range(automatic_reference_nozzle).max_height));
    const double base_height = fallback / subdivision;
    return base_height * adaptive_layer_band_size(diameter, automatic_reference_nozzle, base_height);
}

double extruder_layer_height_for_filament(const LayerHeightTools &tools, unsigned int filament, double fallback, double automatic_reference_nozzle)
{
    return slot_layer_height(layer_height_slot(tools, filament), tools, filament, fallback, automatic_reference_nozzle);
}

bool has_range_extruder_layer_height(const LayerHeightTools &tools, const PrintRegionConfig &region, unsigned int filament)
{
    const auto &heights = region.range_extruder_layer_height;
    bool overridden = false;
    visit_height_slots(tools, filament, [&](size_t slot) {
        overridden = slot < heights.size() && !heights.is_nil(slot) && heights.values[slot] != 0.;
        return !overridden;
    });
    return overridden;
}

static double region_slot_height(const LayerHeightTools &tools, const PrintRegionConfig &region, unsigned int filament,
                                 size_t slot, double fallback, double automatic_reference_nozzle)
{
    const auto &overrides = region.range_extruder_layer_height;
    if (slot < overrides.size() && !overrides.is_nil(slot) && overrides.values[slot] != 0.)
        return overrides.values[slot];
    const double range_height = region.range_base_layer_height.value;
    if (range_height > 0. && region.range_height_all_extruders.value)
        return range_height;
    return slot_layer_height(slot, tools, filament, range_height > 0. ? range_height : fallback,
                             range_height > 0. ? 0. : automatic_reference_nozzle);
}

bool rack_slot_matches_layer_height(const Print &print, unsigned int filament, int slot)
{
    const PrintConfig &config = print.config();
    if (config.filament_map_mode != fmmNozzleManual || !config.handle_hotend_as_extruder.value ||
        filament == 0 || filament > config.filament_nozzle_map.size())
        return true;
    const int pin = config.filament_nozzle_map.values[filament - 1];
    if (pin < 0 || pin == slot)
        return true;
    for (const PrintObject *object : print.objects()) {
        const auto &settings = object->config();
        const bool support = object->has_support_material() &&
            (settings.support_filament.value == int(filament) || settings.support_interface_filament.value == int(filament));
        for (const PrintRegion &region : object->all_regions()) {
            if (!support) {
                std::vector<unsigned int> used;
                region.collect_object_printing_extruders(print, used);
                if (std::find(used.begin(), used.end(), filament - 1) == used.end())
                    continue;
            }
            const auto height = [&](int position) {
                return region_slot_height(print, region.config(), filament, size_t(position), settings.layer_height.value,
                                          object->slicing_parameters().automatic_reference_nozzle);
            };
            if (std::abs(height(pin) - height(slot)) > EPSILON)
                return false;
        }
    }
    return true;
}

double region_layer_height_for_filament(const LayerHeightTools &tools, const PrintRegionConfig &region, unsigned int filament,
                                        double fallback, double automatic_reference_nozzle, bool *ambiguous)
{
    double result = -1.;
    if (ambiguous)
        *ambiguous = false;
    visit_height_slots(tools, filament, [&](size_t slot) {
        const double height = region_slot_height(tools, region, filament, slot, fallback, automatic_reference_nozzle);
        if (result < 0.)
            result = height;
        else if (ambiguous && std::abs(result - height) > EPSILON) {
            *ambiguous = true;
            return false;
        }
        return ambiguous != nullptr;
    });
    return result;
}

double extruder_layer_height_grid(const LayerHeightTools &tools, double fallback, const std::vector<unsigned int> &used_filaments)
{
    if (!has_extruder_layer_heights(tools, used_filaments))
        return fallback;
    // All objects share a micrometre grid, but only tools used by this print contribute to it.
    const double reference = mixed_layer_reference_nozzle(tools, used_filaments);
    long long step = 0;
    for (unsigned int filament : used_filaments) {
        const double height = extruder_layer_height_for_filament(tools, filament + 1, fallback, reference);
        if (!std::isfinite(height) || height <= 0. || height > 1000.)
            return fallback;
        step = std::gcd(step, std::llround(height * 1000.));
    }
    return double(step) / 1000.;
}

std::vector<double> extruder_support_layer_steps(double span, double height, double minimum)
{
    if (span <= EPSILON)
        return {};
    const size_t count = size_t(std::max(1., std::ceil((span - EPSILON) / height)));
    std::vector<double> steps(count, height);
    steps.back() = span - double(count - 1) * height;
    // Preserve the requested height away from a contact boundary. Share a thin remainder
    // with its neighbor instead of changing every support layer's height.
    if (count > 1 && steps.back() < minimum - EPSILON)
        steps[count - 2] = steps.back() = (height + steps.back()) / 2.;
    return steps;
}

bool AdaptiveLayerHeightRange::contains(double height) const
{
    return height >= min_height - EPSILON && height <= max_height + EPSILON;
}

AdaptiveLayerHeightRange extruder_layer_height_range(const LayerHeightTools &tools, unsigned int filament)
{
    const PrintConfig &config = tools.config;
    const size_t extruder = filament == 0 ? 0 : size_t(tools.nozzle_index(filament) - 1);
    const double nozzle = config.nozzle_diameter.get_at(extruder);
    if (config.handle_hotend_as_extruder.value) {
        const double selected = tools.diameter(filament);
        if (selected > 0. && std::abs(selected - nozzle) > EPSILON)
            return {0.07, 0.75 * selected};
    }
    const double minimum = config.min_layer_height.get_at(extruder);
    const double maximum = config.max_layer_height.get_at(extruder);
    return {minimum > 0. ? minimum : 0.07, maximum > 0. ? maximum : 0.75 * nozzle};
}

AdaptiveLayerHeightRange adaptive_layer_height_range(double nozzle_diameter)
{
    return { 0.2 * nozzle_diameter, 0.7 * nozzle_diameter };
}

float support_top_z_for_nozzle(double nozzle_diameter)
{
    static constexpr std::pair<double, float> table[] = {{0.2, 0.1f}, {0.4, 0.2f}, {0.6, 0.2f}, {0.8, 0.4f}};
    const std::pair<double, float> *best = &table[0];
    for (const std::pair<double, float> &entry : table)
        if (std::abs(entry.first - nozzle_diameter) < std::abs(best->first - nozzle_diameter))
            best = &entry;
    return best->second;
}

bool has_multiple_used_nozzle_diameters(const PrintConfig &print_config, const std::vector<unsigned int> &filament_ids)
{
    const LayerHeightTools tools(print_config);
    double first = 0.;
    for (unsigned int filament_id : filament_ids) {
        const double diameter = tools.diameter(filament_id + 1);
        if (diameter <= EPSILON)
            continue;
        if (first <= EPSILON)
            first = diameter;
        else if (std::abs(diameter - first) > EPSILON)
            return true;
    }
    return false;
}

size_t adaptive_layer_band_size(double nozzle_diameter, double min_nozzle_diameter, double base_layer_height)
{
    if (nozzle_diameter <= EPSILON || min_nozzle_diameter <= EPSILON || base_layer_height <= EPSILON)
        return 1;

    const AdaptiveLayerHeightRange range = adaptive_layer_height_range(nozzle_diameter);
    // The layer stack is sliced for the smallest nozzle, so the diameter ratio is the number of layers a
    // larger nozzle covers with one extrusion.
    size_t size = size_t(rounded_nozzle_ratio(nozzle_diameter, min_nozzle_diameter));
    // A base layer height chosen well below what the smallest nozzle needs leaves the ratio too thin to
    // extrude, so the band grows until the nozzle can lay it down in one go.
    while (double(size) * base_layer_height + EPSILON < range.min_height)
        ++size;
    // The window wins over the ratio: a band the nozzle cannot extrude is worse than a thinner one.
    while (size > 1 && double(size) * base_layer_height > range.max_height + EPSILON)
        -- size;
    return double(size) * base_layer_height + EPSILON < range.min_height ? 1 : size;
}

ExPolygons adaptive_printable_pieces(ExPolygons pieces, double nozzle_diameter)
{
    const double min_area = 0.25 * nozzle_diameter * nozzle_diameter;
    const float  erosion  = float(scale_(0.5 * nozzle_diameter));
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [min_area, erosion](const ExPolygon &piece) {
                     return piece.area() * SCALING_FACTOR * SCALING_FACTOR < min_area ||
                            (erosion > 0.f && shrink_ex(ExPolygons { piece }, erosion).empty());
                 }), pieces.end());
    return pieces;
}

ExPolygons adaptive_printable_core(ExPolygons pieces, double nozzle_diameter)
{
    // The area / erosion test runs first, so degenerate slivers never reach the offset below.
    pieces = adaptive_printable_pieces(std::move(pieces), nozzle_diameter);
    const float radius = float(scale_(0.5 * nozzle_diameter));
    if (pieces.empty() || radius <= 0.f)
        return pieces;
    ExPolygons core;
    for (const ExPolygon &piece : pieces) {
        // Clamp to the original piece: the opening only removes what no bead fits into.
        ExPolygons opened = intersection_ex(opening_ex(ExPolygons{ piece }, radius), ExPolygons{ piece });
        append(core, std::move(opened));
    }
    return adaptive_printable_pieces(std::move(core), nozzle_diameter);
}

ExPolygons adaptive_suppressed_orphan_area(const Layer &layer)
{
    Polygons suppressed;
    Polygons extruded;
    for (const LayerRegion *layerm : layer.regions()) {
        if (layerm->adaptive_merge_patches.empty()) {
            polygons_append(extruded, to_polygons(layerm->slices.surfaces));
            continue;
        }
        for (const AdaptiveMergePatch &patch : layerm->adaptive_merge_patches) {
            // Only an orphan carries an explicit footprint. The whole-region marker of a band is left out: the
            // region's material there lies under another extrusion, which is what stands on that step.
            if (patch.group_top && patch.area().empty() && patch.has_suppressed_area())
                polygons_append(suppressed, to_polygons(patch.suppressed_area()));
            else
                polygons_append(extruded, to_polygons(patch.area()));
        }
    }
    if (suppressed.empty())
        return {};
    // A slab spanning this step may still stand where another region lost its orphan.
    return extruded.empty() ? union_ex(suppressed) : diff_ex(union_ex(suppressed), union_ex(extruded));
}

// Cover [bottom_idx, top_idx] with consecutive bands, every one of them inside the printable window and as
// close to band_size layers as the window allows. Returns false when no legal cover exists, which means the
// span is thinner than a single extrusion of this nozzle.
static bool cover_span_with_bands(
    const std::vector<double>      &layer_heights,
    size_t                          bottom_idx,
    size_t                          top_idx,
    size_t                          band_size,
    const AdaptiveLayerHeightRange &height_range,
    std::vector<AdaptiveLayerBand> &bands)
{
    bands.clear();
    if (bottom_idx > top_idx || top_idx >= layer_heights.size())
        return false;

    const size_t layer_count = top_idx - bottom_idx + 1;
    const size_t unreachable = std::numeric_limits<size_t>::max();
    // cost[i] is how far the bands covering the first i layers stray from band_size in total.
    std::vector<size_t> cost(layer_count + 1, unreachable);
    std::vector<size_t> prev(layer_count + 1, 0);
    cost[0] = 0;
    for (size_t end = 1; end <= layer_count; ++ end) {
        double height = 0.;
        for (size_t begin = end; begin-- > 0;) {
            height += layer_heights[bottom_idx + begin];
            if (height > height_range.max_height + EPSILON)
                break;
            if (cost[begin] == unreachable || ! height_range.contains(height))
                continue;
            const size_t size    = end - begin;
            const size_t penalty = size > band_size ? size - band_size : band_size - size;
            // Ties go to the band found last, i.e. to the thickest one, which is also the fastest.
            if (cost[begin] + penalty <= cost[end]) {
                cost[end] = cost[begin] + penalty;
                prev[end] = begin;
            }
        }
    }
    if (cost[layer_count] == unreachable)
        return false;

    for (size_t end = layer_count; end > 0; end = prev[end]) {
        AdaptiveLayerBand band { bottom_idx + prev[end], bottom_idx + end - 1, 0. };
        for (size_t layer_idx = band.bottom_idx; layer_idx <= band.top_idx; ++ layer_idx)
            band.merged_height += layer_heights[layer_idx];
        bands.emplace_back(band);
    }
    std::reverse(bands.begin(), bands.end());
    return true;
}

// Same cost as cover_span_with_bands(), but a span starting at the object base is laid out from the
// bottom up: on a tie a regular band_size band wins, so the remainder of the stack ends up at the top and
// the first layer of a coarse nozzle no longer depends on the object height.
static bool cover_span_from_base(
    const std::vector<double>      &layer_heights,
    size_t                          bottom_idx,
    size_t                          top_idx,
    size_t                          band_size,
    const AdaptiveLayerHeightRange &height_range,
    std::vector<AdaptiveLayerBand> &bands, size_t first_layer_idx)
{
    if (bottom_idx != first_layer_idx)
        return cover_span_with_bands(layer_heights, bottom_idx, top_idx, band_size, height_range, bands);

    bands.clear();
    if (bottom_idx > top_idx || top_idx >= layer_heights.size())
        return false;

    const size_t layer_count = top_idx - bottom_idx + 1;
    const size_t unreachable = std::numeric_limits<size_t>::max();
    // cost[i] is how far the bands covering the layers from i up to the span top stray from band_size.
    std::vector<size_t> cost(layer_count + 1, unreachable);
    std::vector<size_t> next(layer_count + 1, 0);
    cost[layer_count] = 0;
    for (size_t begin = layer_count; begin-- > 0;) {
        double height = 0.;
        for (size_t end = begin + 1; end <= layer_count; ++ end) {
            height += layer_heights[bottom_idx + end - 1];
            if (height > height_range.max_height + EPSILON)
                break;
            if (cost[end] == unreachable || ! height_range.contains(height))
                continue;
            const size_t size    = end - begin;
            const size_t penalty = size > band_size ? size - band_size : band_size - size;
            const size_t total   = cost[end] + penalty;
            // Ties keep a regular band, otherwise go to the thickest one, which is also the fastest.
            if (total < cost[begin] || (total == cost[begin] && next[begin] - begin != band_size)) {
                cost[begin] = total;
                next[begin] = end;
            }
        }
    }
    if (cost[0] == unreachable)
        return false;

    for (size_t begin = 0; begin < layer_count; begin = next[begin]) {
        AdaptiveLayerBand band { bottom_idx + begin, bottom_idx + next[begin] - 1, 0. };
        for (size_t layer_idx = band.bottom_idx; layer_idx <= band.top_idx; ++ layer_idx)
            band.merged_height += layer_heights[layer_idx];
        bands.emplace_back(band);
    }
    return true;
}

std::vector<AdaptiveLayerBand> build_adaptive_layer_bands(
    const std::vector<double>      &layer_heights,
    size_t                          band_size,
    const AdaptiveLayerHeightRange &height_range,
    const std::vector<uint8_t>     &band_tops, bool separate_first_layer)
{
    std::vector<AdaptiveLayerBand> bands;
    // The first band starts at the object base. It is still extruded on its top layer, with a height equal
    // to the complete span, so its lower face stays on the bed or on the object's raft/support substrate.
    // Callers propagate that object-base contact separately from the physical group-top layer id.
    const size_t first_layer_idx = separate_first_layer ? 1 : 0;
    if (separate_first_layer && !layer_heights.empty())
        bands.push_back({0, 0, layer_heights.front()});
    if (band_size < 2 || layer_heights.size() < 2)
        return bands;

    const size_t last_idx = layer_heights.size() - 1;
    // Every marked layer closes a segment, and so does the top of the stack. Bands never straddle a
    // segment boundary, which is what keeps a marked layer from being swallowed and decimated away.
    std::vector<size_t> segment_tops;
    for (size_t layer_idx = first_layer_idx; layer_idx < last_idx; ++ layer_idx)
        if (layer_idx < band_tops.size() && band_tops[layer_idx])
            segment_tops.emplace_back(layer_idx);
    segment_tops.emplace_back(last_idx);

    std::vector<AdaptiveLayerBand> segment_bands;
    size_t bottom_idx      = first_layer_idx;
    size_t last_bottom_idx = first_layer_idx;
    size_t last_band_count = 0;
    for (size_t i = 0; i < segment_tops.size(); ++ i) {
        const size_t top_idx = segment_tops[i];
        if (cover_span_from_base(layer_heights, bottom_idx, top_idx, band_size, height_range, segment_bands, first_layer_idx)) {
            last_bottom_idx = bottom_idx;
            last_band_count = segment_bands.size();
            bands.insert(bands.end(), segment_bands.begin(), segment_bands.end());
            bottom_idx = top_idx + 1;
            continue;
        }
        // Too thin for this nozzle to extrude on its own. Printability outranks the mark, so the segment
        // gives it up and joins the one above by simply not advancing bottom_idx.
        if (i + 1 < segment_tops.size())
            continue;
        // There is nothing above the last segment to join, so take the segment below back and re-cut both
        // at once. This is what keeps the top of the object merged when its tail is shorter than a band.
        if (last_band_count > 0 &&
            cover_span_from_base(layer_heights, last_bottom_idx, top_idx, band_size, height_range, segment_bands, first_layer_idx)) {
            bands.resize(bands.size() - last_band_count);
            bands.insert(bands.end(), segment_bands.begin(), segment_bands.end());
        }
        // Otherwise the whole stack is thinner than one extrusion of this nozzle and nothing merges.
    }
    // A cover may need single-layer groups to bridge a stretch the window cannot span, but such a group is
    // what not merging looks like, so it is not reported as a band.
    bands.erase(std::remove_if(bands.begin(), bands.end(),
                               [separate_first_layer](const AdaptiveLayerBand &band) { return separate_first_layer ? band.top_idx < band.bottom_idx : band.top_idx <= band.bottom_idx; }),
                bands.end());
    return bands;
}

bool pull_adaptive_band_top_to_material(
    AdaptiveLayerBand                &band,
    const std::vector<double>        &layer_heights,
    const AdaptiveLayerHeightRange   &height_range,
    const std::vector<unsigned char> &has_material)
{
    if (band.bottom_idx > band.top_idx || band.top_idx >= layer_heights.size() ||
        band.top_idx >= has_material.size())
        return false;

    // The grid already placed a printable band here. Only the empty-top case needs a shorter top.
    if (has_material[band.top_idx])
        return true;

    size_t top = band.top_idx;
    while (top > band.bottom_idx && ! has_material[top])
        -- top;
    if (! has_material[top])
        return false;

    double height = 0.;
    for (size_t layer_idx = band.bottom_idx; layer_idx <= top; ++ layer_idx)
        height += layer_heights[layer_idx];
    // A single leftover step is not a band: it is what not merging looks like, and it is often
    // thinner than this nozzle can extrude. The caller then prints that layer unmerged, if at all.
    if (top <= band.bottom_idx || ! height_range.contains(height))
        return false;

    band.top_idx       = top;
    band.merged_height = height;
    return true;
}

bool split_adaptive_layer_span(
    const std::vector<double>              &layer_heights,
    size_t                                  bottom_idx,
    size_t                                  top_idx,
    size_t                                  preferred_band_size,
    const AdaptiveLayerHeightRange         &height_range,
    std::vector<std::pair<size_t, size_t>> &groups)
{
    groups.clear();
    if (bottom_idx > top_idx || top_idx >= layer_heights.size() || preferred_band_size == 0)
        return false;
    const size_t layer_count = top_idx - bottom_idx + 1;
    // cost[i] is the total distance from the preferred band size over the first i layers.
    const size_t unreachable = std::numeric_limits<size_t>::max();
    std::vector<size_t> cost(layer_count + 1, unreachable);
    std::vector<size_t> prev(layer_count + 1, 0);
    cost[0] = 0;
    for (size_t end = 1; end <= layer_count; ++end) {
        double height = 0.;
        for (size_t begin = end; begin-- > 0;) {
            height += layer_heights[bottom_idx + begin];
            if (height > height_range.max_height + EPSILON)
                break;
            if (cost[begin] == unreachable || ! height_range.contains(height))
                continue;
            const size_t size    = end - begin;
            const size_t penalty = size > preferred_band_size ? size - preferred_band_size :
                                                                  preferred_band_size - size;
            // Prefer the thicker final band when two covers deviate equally from the fixed grid.
            if (cost[begin] + penalty <= cost[end]) {
                cost[end] = cost[begin] + penalty;
                prev[end] = begin;
            }
        }
    }
    if (cost[layer_count] == unreachable)
        return false;

    for (size_t end = layer_count; end > 0; end = prev[end])
        groups.emplace_back(bottom_idx + prev[end], bottom_idx + end - 1);
    std::reverse(groups.begin(), groups.end());
    return true;
}

} // namespace Slic3r
