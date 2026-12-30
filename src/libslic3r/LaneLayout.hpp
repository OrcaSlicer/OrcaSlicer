#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace Slic3r {

class Print;
class PrintConfig;

// mm3. A Type 1 prime tower purges at least this much for a filament change that needs a purge.
inline constexpr float g_min_purge_volume = 100.f;

// What a print flushes on a printer whose toolheads are fed from several lanes (lane_feeds).
struct LaneLayoutCost
{
    // Times a toolhead changes from one of its filaments to another.
    int    lane_swaps{ 0 };
    // mm of filament: the flush lengths the filament change G-code is given after the first filament
    // of each toolhead, added up.
    double flushed_length{ 0. };
};

// The flush settings of a print, laid out as in its config.
struct LaneFlushSettings
{
    size_t              filament_count{ 0 };
    size_t              mixed_slot_count{ 0 }; // the last filaments, which no lane holds
    size_t              toolhead_count{ 0 };
    std::vector<double> flush_volumes_matrix; // mm3, one filament x filament block per toolhead
    std::vector<double> flush_multiplier;     // per toolhead
    std::vector<double> grab_length;          // mm, per toolhead
    std::vector<double> filament_diameter;    // mm, per filament
    double              min_purge_volume{ 0. }; // mm3, the least a change flushes when it flushes at all
};

LaneFlushSettings lane_flush_settings(const PrintConfig &config);

// Flush volume (mm3, multiplier applied) of a 0-based toolhead changing between two 0-based filaments.
double lane_flush_volume(const LaneFlushSettings &settings, size_t toolhead, size_t from, size_t to);
// The same when what the toolhead holds from before the print is unknown: the largest one from the
// other filaments filament_map puts on it, 0 when there are none. A mixed slot and a slot past the
// lane_feeds list are never loaded, so they do not count. Firmware that tracks the loaded filament
// ignores the value when nothing is loaded.
double lane_flush_volume_from_unknown_filament(const PrintConfig &config, size_t toolhead, size_t to);

// The cost of printing the 0-based filaments of filament_sequence in that order when filament f
// feeds the 1-based toolhead toolhead_of_filament[f]. Follows the flush volume GCode::set_extruder, or
// WipeTowerIntegration::append_tcr with a Type 1 tower, passes to the filament change G-code, except for
// the first filament of each toolhead, which is loaded rather than swapped and costs nothing.
LaneLayoutCost lane_layout_cost(const std::vector<unsigned int> &filament_sequence, const std::vector<int> &toolhead_of_filament,
                                const LaneFlushSettings &settings);

struct LaneLayoutAdvice
{
    LaneLayoutCost current;
    LaneLayoutCost best;
    // The 0-based lane to load each filament in for the best cost. Every filament keeps its own
    // lane when no other layout flushes less. A filament no lane holds, such as a mixed slot, has its
    // own number.
    std::vector<int> lane_of_filament;
    // Whether the toolheads have nozzles of different sizes, which the costs do not take into account.
    bool nozzle_sizes_differ = false;

    bool moves_filaments() const;
};

// The 0-based filaments in print order when filament f feeds the 1-based toolhead toolhead_of_filament[f].
// best_lane_layout() calls it concurrently from TBB threads.
using FilamentSequenceOnToolheads = std::function<std::vector<unsigned int>(const std::vector<int> &toolhead_of_filament)>;

// The layout of the filaments over the lanes that flushes least, among the layouts the lane counts
// of the toolheads allow (lane_toolheads: the 1-based toolhead of each lane). A filament's flush volumes
// stay with the filament. The layout that moves the fewest filaments wins a tie. With too many layouts
// to try them all, the current layout is improved step by step instead, which may miss the best one.
// Nothing without lanes or when a printed filament has no lane.
std::optional<LaneLayoutAdvice> best_lane_layout(const FilamentSequenceOnToolheads &filament_sequence_on, const std::vector<int> &lane_toolheads,
                                                 const LaneFlushSettings &settings);

// best_lane_layout() for a sliced print, over the lanes of its configured_lane_feeds(). Nothing on a printer that does
// not flush per toolhead or has no such lanes, or when printing by object.
std::optional<LaneLayoutAdvice> lane_layout_advice(const Print &print);

} // namespace Slic3r
