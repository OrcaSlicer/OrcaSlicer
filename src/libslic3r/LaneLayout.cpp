#include "LaneLayout.hpp"

#include "GCode/ToolOrdering.hpp"
#include "MachineTopology.hpp"
#include "ParallelForFirstError.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <math.h>
#include <optional>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Layouts evaluated at most: every layout when there are no more, otherwise steps of the stepwise search.
constexpr size_t max_layouts_tried = 2000;
constexpr double length_tolerance  = 1e-6;

// As ConfigOptionVector::get_at(): the first value stands in for a missing one.
double value_at(const std::vector<double> &values, size_t idx, double fallback)
{
    return values.empty() ? fallback : values[idx < values.size() ? idx : 0];
}

bool flushes_less(const LaneLayoutCost &cost, const LaneLayoutCost &than)
{
    if (std::abs(cost.flushed_length - than.flushed_length) > length_tolerance)
        return cost.flushed_length < than.flushed_length;
    return cost.lane_swaps < than.lane_swaps;
}

bool flushes_the_same(const LaneLayoutCost &cost, const LaneLayoutCost &as)
{
    return !flushes_less(cost, as) && !flushes_less(as, cost);
}

// Finds the layout that flushes least among the assignments of the printed filaments to the toolheads
// that the lane counts allow: by trying every assignment when there are at most max_layouts_tried,
// otherwise by improving the current layout step by step.
class LayoutSearch
{
public:
    LayoutSearch(const FilamentSequenceOnToolheads &filament_sequence_on, const std::vector<int> &lane_toolheads, const LaneFlushSettings &settings)
        : m_sequence_on(filament_sequence_on)
        , m_lane_toolheads(lane_toolheads)
        , m_settings(settings)
        , m_current_sequence(filament_sequence_on(lane_toolheads))
        , m_filaments_with_lane(std::min(lane_toolheads.size(), settings.filament_count - settings.mixed_slot_count))
    {
        m_printed = m_current_sequence;
        std::sort(m_printed.begin(), m_printed.end());
        m_printed.erase(std::unique(m_printed.begin(), m_printed.end()), m_printed.end());
        for (const int toolhead : lane_toolheads)
            if (std::find(m_toolheads.begin(), m_toolheads.end(), toolhead) == m_toolheads.end())
                m_toolheads.push_back(toolhead);
    }

    std::optional<LaneLayoutAdvice> run()
    {
        if (m_lane_toolheads.empty() || (!m_printed.empty() && m_printed.back() >= m_filaments_with_lane))
            return std::nullopt;

        m_advice.lane_of_filament.resize(m_settings.filament_count);
        for (size_t filament = 0; filament < m_advice.lane_of_filament.size(); ++filament)
            m_advice.lane_of_filament[filament] = int(filament);
        m_advice.current = lane_layout_cost(m_current_sequence, m_lane_toolheads, m_settings);
        m_advice.best    = m_advice.current;
        m_fewest_moves   = 0;

        m_toolhead_of_printed.assign(m_printed.size(), 0);
        size_t assignments = 0;
        if (assign_from(0, [&assignments]() { return ++assignments <= max_layouts_tried; })) {
            std::vector<std::vector<int>> layouts;
            layouts.reserve(assignments);
            assign_from(0, [this, &layouts]() {
                layouts.push_back(lanes_of_assignment());
                return true;
            });
            keep_best(layouts);
        } else
            improve_stepwise();
        return m_advice;
    }

private:
    size_t lanes_of(int toolhead) const { return std::count(m_lane_toolheads.begin(), m_lane_toolheads.end(), toolhead); }

    bool is_printed(size_t filament) const { return std::binary_search(m_printed.begin(), m_printed.end(), unsigned(filament)); }

    // Calls on_assignment for every assignment of the printed filaments to the toolheads; false when
    // on_assignment stops it.
    bool assign_from(size_t printed_idx, const std::function<bool()> &on_assignment)
    {
        if (printed_idx == m_printed.size())
            return on_assignment();
        for (const int toolhead : m_toolheads) {
            if (size_t(std::count(m_toolhead_of_printed.begin(), m_toolhead_of_printed.begin() + printed_idx, toolhead)) >= lanes_of(toolhead))
                continue;
            m_toolhead_of_printed[printed_idx] = toolhead;
            if (!assign_from(printed_idx + 1, on_assignment))
                return false;
        }
        return true;
    }

    // The lane of every filament with one for the assignment in m_toolhead_of_printed.
    std::vector<int> lanes_of_assignment() const
    {
        // A filament stays in its lane where the assignment allows; one that moves takes the first
        // free lane of its toolhead. Filaments that are not printed fill what is left; lanes past
        // the filaments stay free.
        const size_t      lane_count = m_lane_toolheads.size();
        std::vector<int>  lane_of_filament(m_filaments_with_lane, -1);
        std::vector<bool> lane_taken(lane_count, false);
        for (size_t i = 0; i < m_printed.size(); ++i) {
            const unsigned int filament = m_printed[i];
            if (m_lane_toolheads[filament] == m_toolhead_of_printed[i]) {
                lane_of_filament[filament] = int(filament);
                lane_taken[filament]       = true;
            }
        }
        const auto take_free_lane = [&](size_t filament, const auto &fits) {
            for (size_t lane = 0; lane < lane_count; ++lane)
                if (!lane_taken[lane] && fits(lane)) {
                    lane_of_filament[filament] = int(lane);
                    lane_taken[lane]           = true;
                    return;
                }
        };
        for (size_t i = 0; i < m_printed.size(); ++i)
            if (lane_of_filament[m_printed[i]] == -1)
                take_free_lane(m_printed[i], [&](size_t lane) { return m_lane_toolheads[lane] == m_toolhead_of_printed[i]; });
        for (size_t filament = 0; filament < m_filaments_with_lane; ++filament)
            if (lane_of_filament[filament] == -1 && !lane_taken[filament]) {
                lane_of_filament[filament] = int(filament);
                lane_taken[filament]       = true;
            }
        for (size_t filament = 0; filament < m_filaments_with_lane; ++filament)
            if (lane_of_filament[filament] == -1)
                take_free_lane(filament, [](size_t) { return true; });
        return lane_of_filament;
    }

    // Called concurrently: reads the search's settings only.
    LaneLayoutCost cost_of(const std::vector<int> &lane_of_filament) const
    {
        std::vector<int> toolhead_of_filament(m_filaments_with_lane);
        for (size_t filament = 0; filament < m_filaments_with_lane; ++filament)
            toolhead_of_filament[filament] = m_lane_toolheads[lane_of_filament[filament]];
        return lane_layout_cost(m_sequence_on(toolhead_of_filament), toolhead_of_filament, m_settings);
    }

    // Costs the layouts in parallel, then goes through them in order and keeps each one that flushes
    // less than the best so far, or the same moving fewer filaments.
    void keep_best(const std::vector<std::vector<int>> &layouts)
    {
        std::vector<LaneLayoutCost> costs(layouts.size());
        parallel_for_first_error(layouts.size(), 1, [this, &layouts, &costs](size_t idx) { costs[idx] = cost_of(layouts[idx]); });

        for (size_t idx = 0; idx < layouts.size(); ++idx) {
            const std::vector<int> &lane_of_filament = layouts[idx];
            int                     moves            = 0;
            for (size_t filament = 0; filament < lane_of_filament.size(); ++filament)
                moves += lane_of_filament[filament] != int(filament);
            if (flushes_less(costs[idx], m_advice.best) || (flushes_the_same(costs[idx], m_advice.best) && moves < m_fewest_moves)) {
                m_advice.best  = costs[idx];
                m_fewest_moves = moves;
                std::copy(lane_of_filament.begin(), lane_of_filament.end(), m_advice.lane_of_filament.begin());
            }
        }
    }

    // Each round tries every step from the best layout so far: a printed filament exchanging lanes
    // with another filament or moving to a free lane, onto another toolhead. Stops when a round
    // flushes no less or max_layouts_tried layouts were evaluated.
    void improve_stepwise()
    {
        const size_t lane_count  = m_lane_toolheads.size();
        size_t       evaluations = 0;
        for (;;) {
            const LaneLayoutCost   round_start = m_advice.best;
            const std::vector<int> layout(m_advice.lane_of_filament.begin(), m_advice.lane_of_filament.begin() + m_filaments_with_lane);
            std::vector<int>       filament_in_lane(lane_count, -1);
            for (size_t filament = 0; filament < layout.size(); ++filament)
                filament_in_lane[layout[filament]] = int(filament);

            std::vector<std::vector<int>> steps;
            for (const unsigned int filament : m_printed)
                for (size_t lane = 0; lane < lane_count; ++lane) {
                    const int other = filament_in_lane[lane];
                    // An exchange of two printed filaments is tried from the lower one.
                    if (m_lane_toolheads[lane] == m_lane_toolheads[layout[filament]] || (other != -1 && unsigned(other) < filament && is_printed(other)))
                        continue;
                    std::vector<int> step = layout;
                    step[filament]        = int(lane);
                    if (other != -1)
                        step[other] = layout[filament];
                    steps.push_back(std::move(step));
                }

            const bool budget_spent = steps.size() > max_layouts_tried - evaluations;
            if (budget_spent)
                steps.resize(max_layouts_tried - evaluations);
            evaluations += steps.size();
            keep_best(steps);
            if (budget_spent || !flushes_less(m_advice.best, round_start))
                return;
        }
    }

    const FilamentSequenceOnToolheads &m_sequence_on;
    const std::vector<int>          &m_lane_toolheads;
    const LaneFlushSettings         &m_settings;
    const std::vector<unsigned int>  m_current_sequence; // the sequence on the current layout
    const size_t                     m_filaments_with_lane;
    std::vector<unsigned int>        m_printed;   // the filaments of the sequence, each once
    std::vector<int>                 m_toolheads; // the toolheads of the lanes, each once
    std::vector<int>                 m_toolhead_of_printed;
    int                              m_fewest_moves{ 0 };
    LaneLayoutAdvice                 m_advice;
};

} // namespace

LaneFlushSettings lane_flush_settings(const PrintConfig &config)
{
    const std::vector<unsigned char> &is_mixed = config.filament_is_mixed.values;
    LaneFlushSettings settings;
    settings.filament_count       = config.filament_colour.values.size();
    settings.mixed_slot_count     = std::count(is_mixed.begin(), is_mixed.begin() + std::min(settings.filament_count, is_mixed.size()), true);
    settings.toolhead_count       = config.nozzle_diameter.values.size();
    settings.flush_volumes_matrix = config.flush_volumes_matrix.values;
    settings.flush_multiplier     = config.flush_multiplier.values;
    settings.grab_length          = config.grab_length.values;
    settings.filament_diameter    = config.filament_diameter.values;
    return settings;
}

double lane_flush_volume(const LaneFlushSettings &settings, size_t toolhead, size_t from, size_t to)
{
    const size_t block_size = settings.toolhead_count == 0 ? 0 : settings.flush_volumes_matrix.size() / settings.toolhead_count;
    const size_t idx        = from * settings.filament_count + to;
    if (toolhead >= settings.toolhead_count || idx >= block_size)
        return 0.;
    return settings.flush_volumes_matrix[toolhead * block_size + idx] * value_at(settings.flush_multiplier, toolhead, 1.);
}

double lane_flush_volume_from_unknown_filament(const PrintConfig &config, size_t toolhead, size_t to)
{
    const LaneFlushSettings           settings             = lane_flush_settings(config);
    const std::vector<int>           &toolhead_of_filament = config.filament_map.values;
    const std::vector<unsigned char> &is_mixed             = config.filament_is_mixed.values;
    const std::vector<int>           &synced               = config.filament_synced_toolhead.values;
    const size_t                      lane_count           = configured_lane_feeds(config).size();

    const size_t filament_count = std::min(toolhead_of_filament.size(), settings.filament_count);

    double volume = 0.;
    for (size_t from = 0; from < filament_count; ++from) {
        const bool mixed = from < is_mixed.size() && is_mixed[from] != 0;
        // Without lane_feeds the map comes from a printer that takes a filament_mapping.
        const bool placed = lane_count == 0 || from < lane_count || (from < synced.size() && synced[from] > 0);
        if (from != to && !mixed && placed && toolhead_of_filament[from] == int(toolhead) + 1)
            volume = std::max(volume, lane_flush_volume(settings, toolhead, from, to));
    }
    return volume;
}

LaneLayoutCost lane_layout_cost(const std::vector<unsigned int> &filament_sequence, const std::vector<int> &toolhead_of_filament,
                                const LaneFlushSettings &settings)
{
    LaneLayoutCost   cost;
    std::vector<int> last_filament_of_toolhead(settings.toolhead_count, -1);
    int              printing = -1;
    for (const unsigned int filament : filament_sequence) {
        if (int(filament) == printing)
            continue;
        if (filament >= toolhead_of_filament.size() || toolhead_of_filament[filament] < 1 ||
            size_t(toolhead_of_filament[filament]) > settings.toolhead_count)
            break;
        const size_t toolhead = size_t(toolhead_of_filament[filament] - 1);
        const int    previous = last_filament_of_toolhead[toolhead];

        last_filament_of_toolhead[toolhead] = int(filament);
        printing                            = int(filament);
        if (previous == -1)
            continue;

        double       volume   = std::max(0., lane_flush_volume(settings, toolhead, size_t(previous), filament) -
                                                 value_at(settings.grab_length, toolhead, 0.) * 2.4);
        if (volume >= EPSILON)
            volume = std::max(volume, settings.min_purge_volume);
        const double diameter = value_at(settings.filament_diameter, filament, 1.75);
        cost.flushed_length  += volume / (M_PI / 4. * diameter * diameter);
        if (previous != int(filament))
            ++cost.lane_swaps;
    }
    return cost;
}

bool LaneLayoutAdvice::moves_filaments() const
{
    for (size_t filament = 0; filament < lane_of_filament.size(); ++filament)
        if (lane_of_filament[filament] != int(filament))
            return true;
    return false;
}

std::optional<LaneLayoutAdvice> best_lane_layout(const FilamentSequenceOnToolheads &filament_sequence_on, const std::vector<int> &lane_toolheads,
                                                 const LaneFlushSettings &settings)
{
    return LayoutSearch(filament_sequence_on, lane_toolheads, settings).run();
}

std::optional<LaneLayoutAdvice> lane_layout_advice(const Print &print)
{
    const PrintConfig &config = print.config();
    if (!print.flushes_per_toolhead() || config.print_sequence.value == PrintSequence::ByObject)
        return std::nullopt;
    const std::vector<int> lane_toolheads = configured_lane_feeds(config);
    // The advice moves spools between lanes, taking filament n to be in lane n. A synced filament need not be.
    if (lane_toolheads.empty() || planned_lane_toolheads(print.full_print_config(), config.filament_synced_toolhead.values) != lane_toolheads)
        return std::nullopt;

    LaneFlushSettings flush_settings = lane_flush_settings(config);
    if (print.has_wipe_tower() && print.wipe_tower_type() == WipeTowerType::Type1)
        flush_settings.min_purge_volume = g_min_purge_volume;
    const ToolOrdering             &tool_ordering = print.get_tool_ordering();
    std::optional<LaneLayoutAdvice> advice        = best_lane_layout(
        [&tool_ordering](const std::vector<int> &toolhead_of_filament) { return tool_ordering.filament_sequence_on_toolheads(toolhead_of_filament); },
        lane_toolheads, flush_settings);
    const std::vector<double> &nozzle_diameters = config.nozzle_diameter.values;
    if (advice)
        advice->nozzle_sizes_differ = std::adjacent_find(nozzle_diameters.begin(), nozzle_diameters.end(), std::not_equal_to<>()) !=
                                      nozzle_diameters.end();
    return advice;
}

} // namespace Slic3r
