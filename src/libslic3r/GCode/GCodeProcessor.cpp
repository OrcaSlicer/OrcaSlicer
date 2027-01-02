#include "libslic3r/ArcFitter.hpp"
#include "ExclusionVolumePathCheck.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/BeltTransform.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/CommonDefs.hpp"
#include "ExtrusionEntity.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "GCodeWriter.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/Polygon.hpp"
#include "PrintConfig.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r_version.h"
#include "GCodeProcessor.hpp"
#include "SpareBlocks.hpp"

#include <algorithm>
#include <array>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/constants.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/filesystem/path.hpp>
#include <tbb/blocked_range.h>
#include <tbb/parallel_reduce.h>

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <exception>
#include <deque>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <cctype>
#include <cstdlib>
#include <climits>
#include <fast_float/fast_float.h>

#include <float.h>
#include <assert.h>
#include <memory>
#include <numeric>
#include <optional>
#include <iterator>
#include <functional>
#include <math.h>
#include <map>
#include <limits>
#include <mutex>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <utility>
#include <charconv>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

#if __has_include(<charconv>)
    #include <charconv>
    #include <utility>
#endif

#include <chrono>

#include "Geometry/ArcWelder.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"

static const float DEFAULT_TOOLPATH_WIDTH = 0.4f;
static const float DEFAULT_TOOLPATH_HEIGHT = 0.2f;

static const float INCHES_TO_MM = 25.4f;
static const float MMMIN_TO_MMSEC = 1.0f / 60.0f;
static const float DRAW_ARC_TOLERANCE = 0.0125f;            //0.0125mm tolerance for drawing arc

static const float DEFAULT_ACCELERATION = 1500.0f; // Prusa Firmware 1_75mm_MK2
static const float DEFAULT_RETRACT_ACCELERATION = 1500.0f; // Prusa Firmware 1_75mm_MK2
static const float DEFAULT_TRAVEL_ACCELERATION = 1250.0f;

static const size_t MIN_EXTRUDERS_COUNT = 5;
static const float DEFAULT_FILAMENT_DIAMETER = 1.75f;
static const int   DEFAULT_FILAMENT_HRC = 0;
static const float DEFAULT_FILAMENT_COST = 29.99f;
static const int   DEFAULT_FILAMENT_VITRIFICATION_TEMPERATURE = 0;
static const Slic3r::Vec3f DEFAULT_EXTRUDER_OFFSET = Slic3r::Vec3f::Zero();

namespace Slic3r {

const std::vector<std::string> GCodeProcessor::Reserved_Tags = {
    " FEATURE: ",
    " WIPE_START",
    " WIPE_END",
    " LAYER_HEIGHT: ",
    " LINE_WIDTH: ",
    " CHANGE_LAYER",
    " COLOR_CHANGE",
    " PAUSE_PRINTING",
    " CUSTOM_GCODE",
    "_GP_FIRST_LINE_M73_PLACEHOLDER",
    "_GP_LAST_LINE_M73_PLACEHOLDER",
    "_GP_ESTIMATED_PRINTING_TIME_PLACEHOLDER",
    "_GP_TOTAL_LAYER_NUMBER_PLACEHOLDER",
    " MANUAL_TOOL_CHANGE ",
    "_DURING_PRINT_EXHAUST_FAN",
    " WIPE_TOWER_START",
    " WIPE_TOWER_END",
    " PA_CHANGE:",
    "@PRINT_TIME_TOTAL_SEC@",
    "@PRINT_TIME_DAY@",
    "@PRINT_TIME_HOUR@",
    "@PRINT_TIME_MINUTE@",
    "@PRINT_TIME_SEC@",
    "@USED_FILAMENT_LENGTH@",
    "@NORMAL_PRINT_TIME@",
    "@SILENT_PRINT_TIME@",
    "@TOTAL_WEIGHT@",
    "@TOTAL_COST@",
    "@TOTAL_WIPE_TOWER_COST@",
    "@TOTAL_WIPE_TOWER_FILAMENT@",
    " OUTER_OVERHANG_WALL",
    // Orca: Store the unsupported extrusion-width percentage for preview coloring.
    " OVERHANG: ",
    // Orca: Preserve the reference-plane spacing independently of the extrusion's HEIGHT tag.
    " OVERHANG_Z_DISTANCE: ",
    // Orca: Chunked local overhang samples for a fitted arc.
    " OVERHANG_ARC: ",
    // Orca: Inline marker binding the preceding samples to this exact arc command.
    " OVERHANG_ARC_APPLY",
    " OVERHANG_LINE: ",
    " OVERHANG_LINE_APPLY"
};

const std::vector<std::string> GCodeProcessor::Reserved_Tags_compatible = {
    "TYPE:",
    "WIPE_START",
    "WIPE_END",
    "HEIGHT:",
    "WIDTH:",
    "LAYER_CHANGE",
    "COLOR_CHANGE",
    "PAUSE_PRINT",
    "CUSTOM_GCODE",
    "_GP_FIRST_LINE_M73_PLACEHOLDER",
    "_GP_LAST_LINE_M73_PLACEHOLDER",
    "_GP_ESTIMATED_PRINTING_TIME_PLACEHOLDER",
    "_GP_TOTAL_LAYER_NUMBER_PLACEHOLDER",
    " MANUAL_TOOL_CHANGE ",
    "_DURING_PRINT_EXHAUST_FAN",
    " WIPE_TOWER_START",
    " WIPE_TOWER_END",
    " PA_CHANGE:",
    "@PRINT_TIME_TOTAL_SEC@",
    "@PRINT_TIME_DAY@",
    "@PRINT_TIME_HOUR@",
    "@PRINT_TIME_MINUTE@",
    "@PRINT_TIME_SEC@",
    "@USED_FILAMENT_LENGTH@",
    "@NORMAL_PRINT_TIME@",
    "@SILENT_PRINT_TIME@",
    "@TOTAL_WEIGHT@",
    "@TOTAL_COST@",
    "@TOTAL_WIPE_TOWER_COST@",
    "@TOTAL_WIPE_TOWER_FILAMENT@",
    " OUTER_OVERHANG_WALL",
    "OVERHANG:",
    "OVERHANG_Z_DISTANCE:",
    "OVERHANG_ARC:",
    "OVERHANG_ARC_APPLY",
    "OVERHANG_LINE:",
    "OVERHANG_LINE_APPLY"
};


const std::string GCodeProcessor::Flush_Start_Tag = " FLUSH_START";
const std::string GCodeProcessor::Flush_End_Tag = " FLUSH_END";
const std::string GCodeProcessor::VFlush_Start_Tag = " VFLUSH_START";
const std::string GCodeProcessor::VFlush_End_Tag  = " VFLUSH_END";

//Orca: External device purge tag
const std::string GCodeProcessor::External_Purge_Tag = " EXTERNAL_PURGE";

// SKIPPABLE region tags. SKIPTYPE carries a trailing "<type>" payload so it is matched with
// starts_with; START/END are whole-line tags.
const std::string GCodeProcessor::Skippable_Start_Tag = " SKIPPABLE_START";
const std::string GCodeProcessor::Skippable_End_Tag   = " SKIPPABLE_END";
const std::string GCodeProcessor::Skippable_Type_Tag  = " SKIPTYPE: ";

// Usage-block builder markers. START/END machine-gcode markers are whole-line tags; the
// NOZZLE_CHANGE_* and CP_TOOLCHANGE_WIPE tags carry an OF/NF/ON/NN or CT/FL payload and are
// matched with starts_with.
const std::string GCodeProcessor::Machine_Start_GCode_End_Tag = " MACHINE_START_GCODE_END";
const std::string GCodeProcessor::Filament_Change_GCode_Start_Tag = " FilamentChangeGCodeStart";
const std::string GCodeProcessor::Filament_Change_GCode_End_Tag = " FilamentChangeGCodeEnd";
const std::string GCodeProcessor::Machine_End_GCode_Start_Tag = " MACHINE_END_GCODE_START";
const std::string GCodeProcessor::Nozzle_Change_Start_Tag      = " NOZZLE_CHANGE_START";
const std::string GCodeProcessor::Nozzle_Change_End_Tag        = " NOZZLE_CHANGE_END";
const std::string GCodeProcessor::Toolchange_Wipe_Tag          = " CP_TOOLCHANGE_WIPE";

const float GCodeProcessor::Wipe_Width = 0.05f;
const float GCodeProcessor::Wipe_Height = 0.05f;

static void set_option_value(ConfigOptionFloats& option, size_t id, float value)
{
    if (id < option.values.size())
        option.values[id] = static_cast<double>(value);
};

static float get_option_value(const ConfigOptionFloats& option, size_t id)
{
    return option.values.empty() ? 0.0f :
        ((id < option.values.size()) ? static_cast<float>(option.values[id]) : static_cast<float>(option.values.front()));
}

static float estimated_acceleration_distance(float initial_rate, float target_rate, float acceleration)
{
    return (acceleration == 0.0f) ? 0.0f : (sqr(target_rate) - sqr(initial_rate)) / (2.0f * acceleration);
}

static float intersection_distance(float initial_rate, float final_rate, float acceleration, float distance)
{
    return (acceleration == 0.0f) ? 0.0f : (2.0f * acceleration * distance - sqr(initial_rate) + sqr(final_rate)) / (4.0f * acceleration);
}

static float speed_from_distance(float initial_feedrate, float distance, float acceleration)
{
    // to avoid invalid negative numbers due to numerical errors
    const float value = std::max(0.0f, sqr(initial_feedrate) + 2.0f * acceleration * distance);
    return ::sqrt(value);
}

// Calculates the maximum allowable speed at this point when you must be able to reach target_velocity using the
// acceleration within the allotted distance.
static float max_allowable_speed(float acceleration, float target_velocity, float distance)
{
    // to avoid invalid negative numbers due to numerical errors
    const float value = std::max(0.0f, sqr(target_velocity) - 2.0f * acceleration * distance);
    return std::sqrt(value);
}

static float acceleration_time_from_distance(float initial_feedrate, float distance, float acceleration)
{
    return (acceleration != 0.0f) ? (speed_from_distance(initial_feedrate, distance, acceleration) - initial_feedrate) / acceleration : 0.0f;
}

// The id after the last "id:", so that a colon in the object's name is not read as the separator:
// "; printing object <name> id:<n> copy <m>" and "; start printing object, unique label id: <n>".
static int get_object_label_id(const std::string_view comment_1)
{
    std::string      comment(comment_1);
    auto pos = comment.rfind("id:");
    if (pos == std::string::npos)
        return -1;
    std::string num_str = comment.substr(pos + 3);
    int id = -1;
    try {
        id = stoi(num_str);
    }
    catch (const std::exception &) {}
    return id;
}

static float get_z_height(const std::string_view comment_1)
{
    std::string comment(comment_1);
    auto pos = comment.find(":");
    std::string num_str = comment.substr(pos + 1);
    float print_z = 0.0f;
    try {
        print_z = stof(num_str);
    } catch (const std::exception &) {}
    return print_z;
}

CommandProcessor::CommandProcessor()
{
    root = std::make_unique<TrieNode>();
}

void CommandProcessor::register_command(const std::string& str, command_handler_t handler, bool early_quit)
{
    TrieNode* node = root.get();
    for (char ch : str) {
        auto iter = node->children.find(ch);
        if (iter == node->children.end()) {
            std::unique_ptr<TrieNode> new_node = std::make_unique<TrieNode>();
            auto raw_ptr = new_node.get();
            node->children[ch] = std::move(new_node);
            node = raw_ptr;
        }
        else {
            node = iter->second.get();
        }
    }
    if (node->handler != nullptr) {
        assert(false);// duplicated command
    }
    node->handler = handler;
    node->early_quit = early_quit;
}

bool CommandProcessor::process_comand(std::string_view cmd, const GCodeReader::GCodeLine& line)
{
    TrieNode* node = root.get();
    for (char ch : cmd) {
        if (node->early_quit && node->handler) {
            node->handler(line);
            return true;
        }
        auto iter = node->children.find(ch);
        if (iter == node->children.end()) {
            return false;
        }
        node = iter->second.get();
    }
    if (!node || !node->handler)
        return false;
    node->handler(line);
    return true;
}

void GCodeProcessor::CachedPosition::reset()
{
    std::fill(position.begin(), position.end(), FLT_MAX);
    feedrate = FLT_MAX;
}

void GCodeProcessor::CpColor::reset()
{
    counter = 0;
    current = 0;
}

float GCodeProcessor::Trapezoid::acceleration_time(float entry_feedrate, float acceleration) const
{
    return acceleration_time_from_distance(entry_feedrate, acceleration_distance(), acceleration);
}

float GCodeProcessor::Trapezoid::deceleration_time(float distance, float acceleration) const
{
    return acceleration_time_from_distance(cruise_feedrate, deceleration_distance(distance), -acceleration);
}

void GCodeProcessor::TimeBlock::calculate_trapezoid()
{
    float accelerate_distance = std::max(0.0f, estimated_acceleration_distance(feedrate_profile.entry, feedrate_profile.cruise, acceleration));
    const float decelerate_distance = std::max(0.0f, estimated_acceleration_distance(feedrate_profile.cruise, feedrate_profile.exit, -acceleration));
    float cruise_distance = distance - accelerate_distance - decelerate_distance;

    // Not enough space to reach the nominal feedrate.
    // This means no cruising, and we'll have to use intersection_distance() to calculate when to abort acceleration
    // and start braking in order to reach the exit_feedrate exactly at the end of this block.
    if (cruise_distance < 0.0f) {
        accelerate_distance = std::clamp(intersection_distance(feedrate_profile.entry, feedrate_profile.exit, acceleration, distance), 0.0f, distance);
        cruise_distance = 0.0f;
        trapezoid.cruise_feedrate = speed_from_distance(feedrate_profile.entry, accelerate_distance, acceleration);
    }
    else
        trapezoid.cruise_feedrate = feedrate_profile.cruise;

    trapezoid.accelerate_until = accelerate_distance;
    trapezoid.decelerate_after = accelerate_distance + cruise_distance;
}

void GCodeProcessor::TimeMachine::State::reset()
{
    feedrate = 0.0f;
    safe_feedrate = 0.0f;
    axis_feedrate = { 0.0f, 0.0f, 0.0f, 0.0f };
    abs_axis_feedrate = { 0.0f, 0.0f, 0.0f, 0.0f };
    //BBS
    enter_direction = { 0.0f, 0.0f, 0.0f };
    exit_direction = { 0.0f, 0.0f, 0.0f };
    jd_unit_vec = { 0.0f, 0.0f, 0.0f, 0.0f };
}

void GCodeProcessor::TimeMachine::CustomGCodeTime::reset()
{
    needed = false;
    cache = 0.0f;
    times = std::vector<std::pair<CustomGCode::Type, float>>();
}

void GCodeProcessor::TimeMachine::reset()
{
    enabled = false;
    acceleration = 0.0f;
    max_acceleration = 0.0f;
    retract_acceleration = 0.0f;
    max_retract_acceleration = 0.0f;
    travel_acceleration = 0.0f;
    max_travel_acceleration = 0.0f;
    extrude_factor_override_percentage = 1.0f;
    klipper = false;
    minimum_cruise_ratio = 0.5f;
    requested_accel_to_decel = -1.0f;
    klipper_junction_flush = 1.0f;
    klipper_queue_priming = true;
    time = 0.0f;
    stop_times = std::vector<StopTime>();
    curr.reset();
    prev.reset();
    gcode_time.reset();
    blocks = std::vector<TimeBlock>();
    g1_times_cache = G1TimesCache();
    first_layer_time = 0.0f;
    prepare_time = 0.0f;
    m_additional_time_buffer.clear();
    m_blocks_seen = 0;
    m_wait_after_last_move = 0.0f;
}

static void planner_forward_pass_kernel(const GCodeProcessor::TimeBlock& prev, GCodeProcessor::TimeBlock& curr)
{
    //
    // C:\prusa\firmware\Prusa-Firmware-Buddy\lib\Marlin\Marlin\src\module\planner.cpp
    // Line 954
    //
    // If the previous block is an acceleration block, too short to complete the full speed
    // change, adjust the entry speed accordingly. Entry speeds have already been reset,
    // maximized, and reverse-planned. If nominal length is set, max junction speed is
    // guaranteed to be reached. No need to recheck.
    if (!prev.flags.nominal_length && prev.feedrate_profile.entry < curr.feedrate_profile.entry) {
        // Compute the maximum allowable speed
        const float new_entry_speed = max_allowable_speed(-prev.acceleration, prev.feedrate_profile.entry, prev.distance);
        // If true, current block is full-acceleration and we can move the planned pointer forward.
        if (new_entry_speed < curr.feedrate_profile.entry) {
            // Always <= max_entry_speed_sqr. Backward pass sets this.
            curr.feedrate_profile.entry = new_entry_speed;
            curr.flags.recalculate = true;
        }
    }
}

static void planner_reverse_pass_kernel(GCodeProcessor::TimeBlock& curr, const GCodeProcessor::TimeBlock& next)
{
    //
    // C:\prusa\firmware\Prusa-Firmware-Buddy\lib\Marlin\Marlin\src\module\planner.cpp
    // Line 857
    //
    // If entry speed is already at the maximum entry speed, and there was no change of speed
    // in the next block, there is no need to recheck. Block is cruising and there is no need to
    // compute anything for this block,
    // If not, block entry speed needs to be recalculated to ensure maximum possible planned speed.
    const float max_entry_speed = curr.max_entry_speed;
    // Compute maximum entry speed decelerating over the current block from its exit speed.
    // If not at the maximum entry speed, or the previous block entry speed changed
    if (curr.feedrate_profile.entry != max_entry_speed || next.flags.recalculate) {
        // If nominal length true, max junction speed is guaranteed to be reached.
        // If a block can de/ac-celerate from nominal speed to zero within the length of the block, then
        // the current block and next block junction speeds are guaranteed to always be at their maximum
        // junction speeds in deceleration and acceleration, respectively. This is due to how the current
        // block nominal speed limits both the current and next maximum junction speeds. Hence, in both
        // the reverse and forward planners, the corresponding block junction speed will always be at the
        // the maximum junction speed and may always be ignored for any speed reduction checks.
        const float new_entry_speed = curr.flags.nominal_length ? max_entry_speed :
            std::min(max_entry_speed, max_allowable_speed(-curr.acceleration, next.feedrate_profile.entry, curr.distance));
        if (curr.feedrate_profile.entry != new_entry_speed) {
            // Just Set the new entry speed.
            curr.feedrate_profile.entry = new_entry_speed;
            curr.flags.recalculate = true;
        }
    }
}

static void recalculate_trapezoids(std::vector<GCodeProcessor::TimeBlock>& blocks)
{
    GCodeProcessor::TimeBlock* curr = nullptr;
    GCodeProcessor::TimeBlock* next = nullptr;

    for (size_t i = 0; i < blocks.size(); ++i) {
      GCodeProcessor::TimeBlock& b = blocks[i];

        curr = next;
        next = &b;

        if (curr != nullptr) {
            // Recalculate if current block entry or exit junction speed has changed.
            if (curr->flags.recalculate || next->flags.recalculate) {
                // NOTE: Entry and exit factors always > 0 by all previous logic operations.
                curr->feedrate_profile.exit = next->feedrate_profile.entry;
                curr->calculate_trapezoid();
                curr->flags.recalculate = false; // Reset current only to ensure next trapezoid is computed
            }
        }
    }

    // Last/newest block in buffer. Always recalculated.
    if (next != nullptr) {
        next->feedrate_profile.exit = next->safe_feedrate;
        next->calculate_trapezoid();
        next->flags.recalculate = false;
    }
}

GCodeProcessor::TimeMachine::AdditionalBuffer GCodeProcessor::TimeMachine::merge_adjacent_additional_time_blocks(const AdditionalBuffer& buffer)
{
    AdditionalBuffer merged;
    if (buffer.empty())
        return merged;

    AdditionalBufferBlock current_block = buffer.front();
    for (size_t idx = 1; idx < buffer.size(); ++idx) {
        const AdditionalBufferBlock& next_block = buffer[idx];
        if (current_block.first == next_block.first)
            current_block.second += next_block.second;
        else {
            merged.push_back(current_block);
            current_block = next_block;
        }
    }
    merged.push_back(current_block);
    return merged;
}

// Klipper toolhead.py LookAheadQueue.flush: the pseudo-acceleration pass
// reserves cruising distance across a sequence, not separately in each segment.
size_t GCodeProcessor::TimeMachine::plan_klipper(bool lazy)
{
    klipper_junction_flush = requested_accel_to_decel >= 0.0f ? 0.250f : 0.150f;
    klipper_queue_priming = false;
    size_t flush_count = blocks.size();
    bool update_flush_count = lazy;
    float next_start_v2 = 0.0f;
    float next_mcr_start_v2 = 0.0f;
    float peak_cruise_v2 = 0.0f;
    size_t pending = 0;
    for (size_t i = blocks.size(); i-- > 0;) {
        TimeBlock& block = blocks[i];
        const float delta_v2 = 2.0f * block.distance * block.acceleration;
        const float reachable_start_v2 = next_start_v2 + delta_v2;
        const float start_v2 = std::min(sqr(block.max_entry_speed), reachable_start_v2);
        const float reachable_mcr_v2 = next_mcr_start_v2 + block.mcr_delta_v2;
        const float mcr_start_v2 = std::min(block.max_mcr_entry_speed_sqr, reachable_mcr_v2);
        float cruise_v2 = -1.0f;
        ++pending;
        if (mcr_start_v2 < reachable_mcr_v2) {
            if (mcr_start_v2 + block.mcr_delta_v2 > next_mcr_start_v2 || pending > 1) {
                // Stop at this block, not past it: the blocks above still have a cruise speed
                // that depends on moves not yet seen, so only [0, i) may be committed.
                if (update_flush_count && peak_cruise_v2 > 0.0f) {
                    flush_count = i;
                    update_flush_count = false;
                }
                peak_cruise_v2 = std::min(sqr(block.feedrate_profile.cruise),
                                          0.5f * (mcr_start_v2 + reachable_mcr_v2));
            }
            // Not the std::min of a list, a library call with MSVC.
            cruise_v2 = std::min(0.5f * (start_v2 + reachable_start_v2),
                                 std::min(sqr(block.feedrate_profile.cruise), peak_cruise_v2));
            pending = 0;
        }
        // Until the forward pass, these fields hold v^2, not speeds; -1 marks
        // an unassigned cruise speed. A lazy return leaves them in this state.
        block.feedrate_profile.entry = start_v2;
        block.feedrate_profile.exit = next_start_v2;
        block.trapezoid.cruise_feedrate = cruise_v2;
        block.peak_cruise_v2 = peak_cruise_v2;
        next_start_v2 = start_v2;
        next_mcr_start_v2 = mcr_start_v2;
    }
    if (update_flush_count)
        return 0;
    // A run of blocks that cannot accelerate is resolved here, once the peak cruise speed of the
    // accelerating block that precedes it is known. Each one takes a running minimum with its own
    // entry speed, seeded from that peak rather than from the setter's own clamped cruise speed.
    float prev_cruise_v2 = 0.0f;
    for (size_t i = 0; i < flush_count; ++i) {
        TimeBlock& block = blocks[i];
        float cruise_v2 = block.trapezoid.cruise_feedrate;
        if (cruise_v2 < 0.0f) {
            cruise_v2 = std::min(prev_cruise_v2, block.feedrate_profile.entry);
            prev_cruise_v2 = cruise_v2;
        } else
            prev_cruise_v2 = block.peak_cruise_v2;
        const float start_v2 = std::min(block.feedrate_profile.entry, cruise_v2);
        const float end_v2 = std::min(block.feedrate_profile.exit, cruise_v2);
        // A zero acceleration would put an infinity in the ramp distances; the Marlin helpers guard
        // their divides the same way and fall back to a pure cruise.
        const float inv_two_accel = block.acceleration > 0.0f ? 0.5f / block.acceleration : 0.0f;
        block.feedrate_profile.entry = std::sqrt(start_v2);
        block.feedrate_profile.exit = std::sqrt(end_v2);
        block.trapezoid.cruise_feedrate = std::sqrt(cruise_v2);
        block.trapezoid.accelerate_until = (cruise_v2 - start_v2) * inv_two_accel;
        block.trapezoid.decelerate_after = block.distance - (cruise_v2 - end_v2) * inv_two_accel;
    }
    return flush_count;
}

void GCodeProcessor::TimeMachine::calculate_time(GCodeProcessorResult& result, PrintEstimatedStatistics::ETimeMode mode, size_t keep_last_n_blocks, float additional_time, EMoveType target_move_type, bool is_final)
{
    if (!enabled)
        return;
    if (blocks.size() > m_blocks_seen)
        m_wait_after_last_move = 0.0f;
    m_blocks_seen = blocks.size();
    if (target_move_type == EMoveType::Noop)
        m_wait_after_last_move += additional_time;
    // Drain buffered delays on the final pass, even with no motion left.
    // A trailing filament change has no later move to receive its time.
    const bool drain_final = is_final && !m_additional_time_buffer.empty();
    if ((klipper ? blocks.empty() : blocks.size() < 2) && !drain_final) {
        // Not enough blocks to attribute the extra time to yet; buffer it so it is
        // applied on a later pass instead of being dropped.
        if (additional_time > 0.0f)
            m_additional_time_buffer.emplace_back(target_move_type, additional_time);
        return;
    }

    assert(klipper || keep_last_n_blocks <= blocks.size());

    // Merge any previously buffered extra time with this call's extra time. Each
    // entry is applied, in order, to the first block matching its target move type
    // (EMoveType::Noop matches any block).
    AdditionalBuffer additional_buffer = m_additional_time_buffer;
    if (additional_time > 0.0f)
        additional_buffer.emplace_back(target_move_type, additional_time);
    additional_buffer = merge_adjacent_additional_time_blocks(additional_buffer);

    size_t n_blocks_process;
    if (klipper) {
        n_blocks_process = plan_klipper(keep_last_n_blocks != 0);
        keep_last_n_blocks = blocks.size() - n_blocks_process;
    } else {
        for (int i = static_cast<int>(blocks.size()) - 1; i > 0; --i)
            planner_reverse_pass_kernel(blocks[i - 1], blocks[i]);
        for (size_t i = 0; i + 1 < blocks.size(); ++i)
            planner_forward_pass_kernel(blocks[i], blocks[i + 1]);
        recalculate_trapezoids(blocks);
        n_blocks_process = blocks.size() - keep_last_n_blocks;
    }
    size_t additional_buffer_idx = 0;
    for (size_t i = 0; i < n_blocks_process; ++i) {
        const TimeBlock& block = blocks[i];
        double motion_time;
        if (klipper && block.trapezoid.cruise_feedrate > 0.0f) {
            // Integrate using the planned speeds. Reconstructing the exit speed
            // from rounded deceleration distance loses precision near a stop.
            const double cruise = block.trapezoid.cruise_feedrate;
            motion_time = block.distance / cruise;
            if (block.acceleration > 0.0f) {
                const double accel_delta = cruise - block.feedrate_profile.entry;
                const double decel_delta = cruise - block.feedrate_profile.exit;
                motion_time += (sqr(accel_delta) + sqr(decel_delta)) / (2.0 * block.acceleration * cruise);
            }
        } else {
            motion_time = block.time();
        }
        double block_time = motion_time;
        if (additional_buffer_idx < additional_buffer.size()) {
            const EMoveType buf_move_type = additional_buffer[additional_buffer_idx].first;
            if (buf_move_type == EMoveType::Noop || buf_move_type == block.move_type) {
                block_time += additional_buffer[additional_buffer_idx].second;
                ++additional_buffer_idx;
            }
        }

        time += block_time;
        // Orca: accumulate per-SkipType time spent inside SKIPPABLE regions, folded into this single
        // calculate_time write site. Fires fleet-wide (the shipping time_lapse_gcode template stamps
        // blocks stTimelapse), but writes only skippable_part_time, which has no g-code-emitting
        // reader until the pre-heat injector consumes it, so output is byte-identical.
        if (block.skippable_type != SkipType::stNone)
            result.skippable_part_time[block.skippable_type] += motion_time;
        result.moves[block.move_id].time[static_cast<size_t>(mode)] = block_time;
        gcode_time.cache += block_time;
        //BBS
        if (block.flags.prepare_stage)
            prepare_time += block_time;

        if (block.layer_id == 1)
            first_layer_time += block_time;

        // detect actual speed moves required to render toolpaths using actual speed
        if (mode == PrintEstimatedStatistics::ETimeMode::Normal) {
            GCodeProcessorResult::MoveVertex& curr_move = result.moves[block.move_id];
            if (curr_move.type != EMoveType::Extrude &&
                curr_move.type != EMoveType::Travel &&
                curr_move.type != EMoveType::Wipe)
              continue;

            assert(curr_move.actual_feedrate == 0.0f);

            GCodeProcessorResult::MoveVertex& prev_move = result.moves[block.move_id - 1];
            const bool interpolate = (prev_move.type == curr_move.type);
            if (!interpolate &&
                prev_move.type != EMoveType::Extrude &&
                prev_move.type != EMoveType::Travel &&
                prev_move.type != EMoveType::Wipe)
                prev_move.actual_feedrate = block.feedrate_profile.entry;

            if (EPSILON < block.trapezoid.accelerate_until && block.trapezoid.accelerate_until < block.distance - EPSILON) {
                const float t = block.trapezoid.accelerate_until / block.distance;
                const Vec3f position = lerp(prev_move.position, curr_move.position, t);
                if ((position - prev_move.position).norm() > EPSILON &&
                    (position - curr_move.position).norm() > EPSILON) {
                    const float delta_extruder = interpolate ? lerp(prev_move.delta_extruder, curr_move.delta_extruder, t) : curr_move.delta_extruder;
                    const float feedrate = curr_move.feedrate; //  ORCA: set feedrate to the gcode feed rate to prevent visualiser from
                                                                // displaying erroneous speed transition when actual speed/actual flow views are NOT selected.
                                                                // interpolate ? lerp(prev_move.feedrate, curr_move.feedrate, t) : curr_move.feedrate;
                    const float width = interpolate ? lerp(prev_move.width, curr_move.width, t) : curr_move.width;
                    const float height = interpolate ? lerp(prev_move.height, curr_move.height, t) : curr_move.height;
                    // ORCA: Fix issue with flow rate changes being visualized incorrectly
                    const float mm3_per_mm = curr_move.mm3_per_mm;
                    const float fan_speed = curr_move.fan_speed;
                    const float temperature = interpolate ? lerp(prev_move.temperature, curr_move.temperature, t) : curr_move.temperature;
                    actual_speed_moves.push_back({
                        block.move_id,
                        position,
                        block.trapezoid.cruise_feedrate,
                        delta_extruder,
                        feedrate,
                        width,
                        height,
                        mm3_per_mm,
                        fan_speed,
                        temperature
                    });
                }
            }

            const bool has_deceleration = block.trapezoid.deceleration_distance(block.distance) > EPSILON;
            if (has_deceleration && block.trapezoid.decelerate_after > block.trapezoid.accelerate_until + EPSILON) {
                const float t = block.trapezoid.decelerate_after / block.distance;
                const Vec3f position = lerp(prev_move.position, curr_move.position, t);
                if ((position - prev_move.position).norm() > EPSILON &&
                    (position - curr_move.position).norm() > EPSILON) {
                    const float delta_extruder = interpolate ? lerp(prev_move.delta_extruder, curr_move.delta_extruder, t) : curr_move.delta_extruder;
                    const float feedrate = curr_move.feedrate; //  ORCA: set feedrate to the gcode feed rate to prevent visualiser from
                                                                // displaying erroneous speed transition when actual speed/actual flow views are NOT selected.
                                                                // interpolate ? lerp(prev_move.feedrate, curr_move.feedrate, t) : curr_move.feedrate;
                    const float width = interpolate ? lerp(prev_move.width, curr_move.width, t) : curr_move.width;
                    const float height = interpolate ? lerp(prev_move.height, curr_move.height, t) : curr_move.height;
                    // ORCA: Fix issue with flow rate changes being visualized incorrectly
                    const float mm3_per_mm = curr_move.mm3_per_mm;
                    const float fan_speed = curr_move.fan_speed;
                    const float temperature = interpolate ? lerp(prev_move.temperature, curr_move.temperature, t) : curr_move.temperature;
                    actual_speed_moves.push_back({
                        block.move_id,
                        position,
                        block.trapezoid.cruise_feedrate,
                        delta_extruder,
                        feedrate,
                        width,
                        height,
                        mm3_per_mm,
                        fan_speed,
                        temperature
                    });
                }
            }

            const bool is_cruise_only = block.trapezoid.is_cruise_only(block.distance);
            actual_speed_moves.push_back({
                block.move_id,
                std::nullopt,
                (is_cruise_only || !has_deceleration) ? block.trapezoid.cruise_feedrate : block.feedrate_profile.exit
            });
        }
        g1_times_cache.push_back({ block.g1_line_id, block.remaining_internal_g1_lines, float(time) });
        // update times for remaining time to printer stop placeholders
        auto it_stop_time = std::lower_bound(stop_times.begin(), stop_times.end(), block.g1_line_id,
            [](const StopTime& t, unsigned int value) { return t.g1_line_id < value; });
        if (it_stop_time != stop_times.end() && it_stop_time->g1_line_id == block.g1_line_id)
            it_stop_time->elapsed_time = float(time);
    }

    // Carry forward any extra time that found no matching block this pass, so it
    // is retried against the blocks of a later pass.
    m_additional_time_buffer.clear();
    if (additional_buffer_idx < additional_buffer.size()) {
        if (is_final) {
            // Orca EOF hardening: no later pass remains to attribute this remainder,
            // so add it to the machine total (and the custom-gcode cache) instead of
            // dropping it. Deliberately NOT attributed to any move vertex, so a stray
            // filament-change delay can never leak into an extrusion role's time.
            // (BambuStudio drops the remainder here.)
            // Leaves out the buffered waits that no move follows, which run once the print is done.
            float leftover = -m_wait_after_last_move;
            for (size_t i = additional_buffer_idx; i < additional_buffer.size(); ++i)
                leftover += additional_buffer[i].second;
            BOOST_LOG_TRIVIAL(debug) << "calculate_time(is_final): leftover=" << leftover
                << "s from " << (additional_buffer.size() - additional_buffer_idx) << " items";
            time += double(leftover);
            gcode_time.cache += leftover;
        } else {
            m_additional_time_buffer.insert(m_additional_time_buffer.end(),
                                            additional_buffer.begin() + additional_buffer_idx,
                                            additional_buffer.end());
        }
    } else {
        m_wait_after_last_move = 0.0f;
    }

    if (keep_last_n_blocks) {
        blocks.erase(blocks.begin(), blocks.begin() + n_blocks_process);

        // Preserve the boundary speed in the Marlin planner. Klipper only flushes
        // moves whose cruise speed is already independent of future moves.
        if (!klipper) {
            TimeBlock& first_block = blocks.front();
            first_block.max_entry_speed = first_block.feedrate_profile.entry;
        }
    } else {
        blocks.clear();
    }
    m_blocks_seen = blocks.size();
}

void GCodeProcessor::TimeProcessor::reset()
{
    extruder_unloaded = true;
    machine_envelope_processing_enabled = false;
    machine_limits = MachineEnvelopeConfig();
    filament_load_times = 0.0f;
    filament_unload_times = 0.0f;
    machine_tool_change_time = 0.0f;


    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        machines[i].reset();
    }
    machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].enabled = true;
}

#if __has_include(<charconv>)
    template <typename T, typename = void>
    struct is_from_chars_convertible : std::false_type {};
    template <typename T>
    struct is_from_chars_convertible<T, std::void_t<decltype(std::from_chars(std::declval<const char*>(), std::declval<const char*>(), std::declval<T&>()))>> : std::true_type {};
#endif

// Returns true if the number was parsed correctly into out and the number spanned the whole input string.
template<typename T>
[[nodiscard]] static inline bool parse_number(const std::string_view sv, T &out)
{
    // https://www.bfilipek.com/2019/07/detect-overload-from-chars.html#example-stdfromchars
#if __has_include(<charconv>)
    // Visual Studio 19 supports from_chars all right.
    // OSX compiler that we use only implements std::from_chars just for ints.
    // GCC that we compile on does not provide <charconv> at all.
    if constexpr (is_from_chars_convertible<T>::value) {
        auto str_end = sv.data() + sv.size();
        auto [end_ptr, error_code] = std::from_chars(sv.data(), str_end, out);
        return error_code == std::errc() && end_ptr == str_end;
    }
    else
#endif
    {
        // Legacy conversion, which is costly due to having to make a copy of the string before conversion.
        try {
            assert(sv.size() < 1024);
            assert(sv.data() != nullptr);
            std::string str { sv };
            size_t read = 0;
            if constexpr (std::is_same_v<T, int>)
                out = std::stoi(str, &read);
            else if constexpr (std::is_same_v<T, long>)
                out = std::stol(str, &read);
            else if constexpr (std::is_same_v<T, float>)
                out = string_to_double_decimal_point(str, &read);
            else if constexpr (std::is_same_v<T, double>)
                out = string_to_double_decimal_point(str, &read);
            return str.size() == read;
        } catch (...) {
            return false;
        }
    }
}

// Orca: parse_number() for overhang metadata, which an empty field never satisfies: the legacy floating-point
// converter reads an empty field as zero. The other converters reject it themselves, so only a build with the legacy
// one can tell the check from the parse.
template<typename T>
[[nodiscard]] static inline bool parse_overhang_number(const std::string_view sv, T &out)
{
    return !sv.empty() && parse_number(sv, out);
}

namespace {
// Writes G-code to a file in blocks and records in lines_ends the file offset after every '\n'
class GCodeFileWriter
{
public:
    GCodeFileWriter(FilePtr& out, const std::string& out_path, std::vector<size_t>& lines_ends, const char* error_message)
        : m_out(out), m_out_path(out_path), m_lines_ends(lines_ends), m_error_message(error_message)
    {}
    ~GCodeFileWriter() { assert(m_buffer.empty() || std::uncaught_exceptions() > 0); }

    void append(std::string_view text)
    {
        const size_t text_pos = m_file_pos + m_buffer.size();
        for (size_t i = text.find('\n'); i != std::string_view::npos; i = text.find('\n', i + 1))
            m_lines_ends.emplace_back(text_pos + i + 1);
        m_buffer += text;
        if (m_buffer.size() >= GCodeProcessor::Output_Block_Size)
            flush();
    }

    void flush()
    {
        if (m_buffer.empty())
            return;
        errno = 0;
        fwrite(m_buffer.data(), 1, m_buffer.size(), m_out.f);
        if (ferror(m_out.f)) {
            // Below the message, the system error says what went wrong.
            const int   error   = errno;
            std::string message = m_error_message;
            if (error != 0)
                message += (message.back() == '\n' ? "" : "\n") + std::string(::strerror(error)) + "\n";
            m_out.close();
            boost::nowide::remove(m_out_path.c_str());
            throw Slic3r::RuntimeError(message);
        }
        m_file_pos += m_buffer.size();
        m_buffer.clear();
    }

private:
    FilePtr&             m_out;
    const std::string&   m_out_path;
    std::vector<size_t>& m_lines_ends;
    const char*          m_error_message;
    std::string          m_buffer;
    size_t               m_file_pos{0};
};
} // namespace

// Helper class to modify and export gcode to file
class ExportLines
{
public:
    struct Backtrace
    {
        float time{60.0f};
        int   steps{10};
        float time_step() const { return time / float(steps); }
    };

    enum class EWriteType { BySize, ByTime };

private:
    struct LineData
    {
        std::string                                                                        line;
        std::array<float, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)> times{0.0f, 0.0f};
    };

    enum ETimeMode {
        Normal  = static_cast<int>(PrintEstimatedStatistics::ETimeMode::Normal),
        Stealth = static_cast<int>(PrintEstimatedStatistics::ETimeMode::Stealth)
    };

#ifndef NDEBUG
    class Statistics
    {
        ExportLines& m_parent;
        size_t       m_max_size{0};
        size_t       m_lines_count{0};
        size_t       m_max_lines_count{0};

    public:
        explicit Statistics(ExportLines& parent) : m_parent(parent) {}

        void add_line(size_t line_size)
        {
            ++m_lines_count;
            m_max_size        = std::max(m_max_size, m_parent.get_size() + line_size);
            m_max_lines_count = std::max(m_max_lines_count, m_lines_count);
        }

        void remove_line() { --m_lines_count; }
        void remove_all_lines() { m_lines_count = 0; }
    };

    Statistics m_statistics;
#endif // NDEBUG

    EWriteType m_write_type{EWriteType::BySize};
    // Time machines containing g1 times cache
    const std::array<GCodeProcessor::TimeMachine, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)>& m_machines;
    // Output file writer
    GCodeFileWriter& m_writer;
    // Current time
    std::array<float, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)> m_times{0.0f, 0.0f};
    // Current size of the cache in bytes
    size_t m_size{0};

    // gcode lines cache, used only when writing by time
    std::deque<LineData> m_lines;
    size_t               m_added_lines_counter{0};
    // final id of each original gcode line; line ids count from 1, so line n is at n - 1
    // used to update m_result.moves[].gcode_id
    std::vector<unsigned int> m_gcode_lines_map;

    size_t m_times_cache_id{0};

public:
    ExportLines(EWriteType type, const std::array<GCodeProcessor::TimeMachine, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)>& machines, GCodeFileWriter& writer)
#ifndef NDEBUG
        : m_statistics(*this)
        , m_write_type(type)
        , m_machines(machines)
        , m_writer(writer){}
#else
        : m_write_type(type), m_machines(machines), m_writer(writer)
    {}
#endif // NDEBUG

        // return: number of internal G1 lines (from G2/G3 splitting) processed
        unsigned int update(const std::string& line, size_t g1_lines_counter)
    {
        unsigned int ret = 0;
        m_gcode_lines_map.push_back(0);

        if (GCodeReader::GCodeLine::cmd_is(line, "G0") || GCodeReader::GCodeLine::cmd_is(line, "G1") ||
            GCodeReader::GCodeLine::cmd_is(line, "G2") || GCodeReader::GCodeLine::cmd_is(line, "G3") ||
            GCodeReader::GCodeLine::cmd_is(line, "G28"))
            ++g1_lines_counter;
        else
            return ret;

        auto init_it = m_machines[Normal].g1_times_cache.begin() + m_times_cache_id;
        auto it      = init_it;
        while (it != m_machines[Normal].g1_times_cache.end() && it->id < g1_lines_counter) {
            ++it;
            ++m_times_cache_id;
        }

        if (it == m_machines[Normal].g1_times_cache.end() || it->id > g1_lines_counter)
            return ret;

        // search for internal G1 lines
        if (GCodeReader::GCodeLine::cmd_is(line, "G2") || GCodeReader::GCodeLine::cmd_is(line, "G3")) {
            while (it != m_machines[Normal].g1_times_cache.end() && it->remaining_internal_g1_lines > 0) {
                ++it;
                ++m_times_cache_id;
                ++g1_lines_counter;
                ++ret;
            }
        }

        if (it != m_machines[Normal].g1_times_cache.end() && it->id == g1_lines_counter) {
            m_times[Normal] = it->elapsed_time;
            if (!m_machines[Stealth].g1_times_cache.empty())
                m_times[Stealth] = (m_machines[Stealth].g1_times_cache.begin() +
                                    std::distance(m_machines[Normal].g1_times_cache.begin(), it))
                                       ->elapsed_time;
        }

        return ret;
    }

    // add the given gcode line to the cache
    void append_line(const std::string& line, const bool ignore_from_move = false)
    {
        if (line.empty())
            return;

        if (m_write_type == EWriteType::ByTime) {
            m_lines.push_back({line, m_times});
#ifndef NDEBUG
            m_statistics.add_line(line.length());
#endif // NDEBUG
            m_size += line.length();
        } else
            m_writer.append(line);
        ++m_added_lines_counter;
        if (!ignore_from_move) {
            assert(!m_gcode_lines_map.empty());
            m_gcode_lines_map.back() = static_cast<unsigned int>(m_added_lines_counter);
        }
    }

    // Lines are written as they are added, so append_unchanged_line() can be used.
    bool writes_directly() const { return m_write_type == EWriteType::BySize; }

    // Same as update() and append_line() for a G0 or G1 line written as it was read. The time that update() keeps for
    // each line is only used when writing by time.
    void append_unchanged_line(std::string_view line)
    {
        assert(writes_directly());
        m_writer.append(line);
        m_gcode_lines_map.push_back(static_cast<unsigned int>(++m_added_lines_counter));
    }

    // Insert the gcode lines required by the command cmd by backtracing into the cache
    void insert_lines(const Backtrace&                                                    backtrace,
                      const std::string&                                                  cmd,
                      std::function<std::string(unsigned int, const std::vector<float>&)> line_inserter,
                      std::function<std::string(const std::string&)>                      line_replacer)
    {
        // Orca: find start pos by seaching G28/G29/PRINT_START/START_PRINT commands
        auto is_start_pos = [](const std::string& curr_cmd) {
            return ascii_iequals(curr_cmd, "G28") || ascii_iequals(curr_cmd, "G29") || ascii_iequals(curr_cmd, "PRINT_START") ||
                   ascii_iequals(curr_cmd, "START_PRINT");
        };
        assert(!m_lines.empty());
        const float time_step           = backtrace.time_step();
        size_t      rev_it_dist         = 0;    // distance from the end of the cache of the starting point of the backtrace
        float       last_time_insertion = 0.0f; // used to avoid inserting two lines at the same time
        for (int i = 0; i < backtrace.steps; ++i) {
            const float backtrace_time_i = (i + 1) * time_step;
            const float time_threshold_i = m_times[Normal] - backtrace_time_i;
            auto        rev_it           = m_lines.rbegin() + rev_it_dist;
            auto        start_rev_it     = rev_it;

            std::string curr_cmd = GCodeReader::GCodeLine::extract_cmd(rev_it->line);
            // backtrace into the cache to find the place where to insert the line
            while (rev_it != m_lines.rend() && rev_it->times[Normal] > time_threshold_i && curr_cmd != cmd && !is_start_pos(curr_cmd)) {
                rev_it->line = line_replacer(rev_it->line);
                ++rev_it;
                if (rev_it != m_lines.rend())
                    curr_cmd = GCodeReader::GCodeLine::extract_cmd(rev_it->line);
            }

            // we met the previous evenience of cmd, or the start position, stop inserting lines
            if (rev_it != m_lines.rend() && (curr_cmd == cmd || is_start_pos(curr_cmd)))
                break;

            // insert the line for the current step
            if (rev_it != m_lines.rend() && rev_it != start_rev_it && rev_it->times[Normal] != last_time_insertion) {
                last_time_insertion = rev_it->times[Normal];
                std::vector<float> time_diffs;
                time_diffs.push_back(m_times[Normal] - last_time_insertion);
                if (!m_machines[Stealth].g1_times_cache.empty())
                    time_diffs.push_back(m_times[Stealth] - rev_it->times[Stealth]);
                const std::string out_line = line_inserter(i + 1, time_diffs);
                rev_it_dist                = std::distance(m_lines.rbegin(), rev_it) + 1;
                m_lines.insert(rev_it.base(), {out_line, rev_it->times});
#ifndef NDEBUG
                m_statistics.add_line(out_line.length());
#endif // NDEBUG
                m_size += out_line.length();
                // synchronize gcode lines map
                for (auto map_it = m_gcode_lines_map.rbegin(); map_it != m_gcode_lines_map.rbegin() + rev_it_dist - 1; ++map_it) {
                    ++*map_it;
                }

                ++m_added_lines_counter;
            }
        }
    }

    // when writing by time, pass the cached lines older than m_times[Normal] - backtrace_time to the writer
    void write(float backtrace_time)
    {
        if (m_write_type != EWriteType::ByTime)
            return;

        while (!m_lines.empty() && m_lines.front().times[Normal] < m_times[Normal] - backtrace_time) {
            const LineData& data = m_lines.front();
            m_writer.append(data.line);
            m_size -= data.line.length();
            m_lines.pop_front();
#ifndef NDEBUG
            m_statistics.remove_line();
#endif // NDEBUG
        }
    }

    // flush the current content of the cache and the writer to file
    void flush()
    {
        while (!m_lines.empty()) {
            m_writer.append(m_lines.front().line);
            m_lines.pop_front();
        }
        m_size = 0;
#ifndef NDEBUG
        m_statistics.remove_all_lines();
#endif // NDEBUG
        m_writer.flush();
    }

    void synchronize_moves(GCodeProcessorResult& result) const
    {
        for (GCodeProcessorResult::MoveVertex& move : result.moves)
            move.gcode_id = remap_gcode_id(move.gcode_id);
    }

    // Map a single first-pass (input) line id to its final output line id. The pre-heat injector's
    // usage/skippable blocks are keyed on the pre-M73 input line id; this rebases them into the
    // output-line-id space the moves and the second pass both use. Sentinel (unsigned)-1 and any
    // id that is not of a line of the file are returned unchanged.
    unsigned int remap_gcode_id(unsigned int gcode_id) const
    {
        return gcode_id > 0 && gcode_id <= m_gcode_lines_map.size() ? m_gcode_lines_map[gcode_id - 1] : gcode_id;
    }

    size_t get_size() const { return m_size; }

    void reserve(size_t lines_count) { m_gcode_lines_map.reserve(lines_count); }
};

void GCodeProcessor::run_post_process()
{
    FilePtr in{ boost::nowide::fopen(m_result.filename.c_str(), "rb") };
    if (in.f == nullptr)
        throw Slic3r::RuntimeError(_u8L("G-code processor post-process export failed.\nCannot open file for reading.\n"));

    // temporary file to contain modified gcode
    std::string out_path = m_result.filename + ".postprocess";
    FilePtr out{ boost::nowide::fopen(out_path.c_str(), "wb") };
    if (out.f == nullptr)
        throw Slic3r::RuntimeError(_u8L("G-code processor post-process export failed.\nCannot open file for writing.\n"));

    std::vector<double> filament_mm(m_result.filaments_count, 0.0);
    std::vector<double> filament_cm3(m_result.filaments_count, 0.0);
    std::vector<double> filament_g(m_result.filaments_count, 0.0);
    std::vector<double> filament_cost(m_result.filaments_count, 0.0);

    double filament_total_g = 0.0;
    double filament_total_cost = 0.0;

    for (const auto& [id, volume] : m_result.print_statistics.total_volumes_per_extruder) {
        filament_mm[id] = volume / (static_cast<double>(M_PI) * sqr(0.5 * m_result.filament_diameters[id]));
        filament_cm3[id] = volume * 0.001;
        filament_g[id] = filament_cm3[id] * double(m_result.filament_densities[id]);
        filament_cost[id] = filament_g[id] * double(m_result.filament_costs[id]) * 0.001;
        filament_total_g += filament_g[id];
        filament_total_cost += filament_cost[id];
    }

    double total_g_wipe_tower = m_print->print_statistics().total_wipe_tower_filament;


    auto time_in_minutes = [](float time_in_seconds) {
        assert(time_in_seconds >= 0.f);
        return int((time_in_seconds + 0.5f) / 60.0f);
    };

    auto time_in_last_minute = [](float time_in_seconds) {
        assert(time_in_seconds <= 60.0f);
        return time_in_seconds / 60.0f;
    };

    auto format_line_M73_main = [this](const std::string& mask, int percent, int time) {
        if(this->m_disable_m73)
            return std::string("");

        char line_M73[64];
        sprintf(line_M73, mask.c_str(),
            std::to_string(percent).c_str(),
            std::to_string(time).c_str());
        return std::string(line_M73);
    };

    auto format_line_M73_stop_int = [this](const std::string& mask, int time) {
        if (this->m_disable_m73)
            return std::string("");
        char line_M73[64];
        sprintf(line_M73, mask.c_str(), std::to_string(time).c_str());
        return std::string(line_M73);
    };

    auto format_line_exhaust_fan_control = [](const std::string& mask,int fan_index,int percent) {
        char line_fan[64] = { 0 };
        sprintf(line_fan,mask.c_str(),
            std::to_string(fan_index).c_str(),
            std::to_string(int((percent/100.0)*255)).c_str());
        return std::string(line_fan);
    };

    auto format_time_float = [](float time) {
        return Slic3r::float_to_string_decimal_point(time, 2);
    };

    auto format_line_M73_stop_float = [this, format_time_float](const std::string& mask, float time) {
        if (this->m_disable_m73)
            return std::string("");
        char line_M73[64];
        sprintf(line_M73, mask.c_str(), format_time_float(time).c_str());
        return std::string(line_M73);
    };

    std::string gcode_line;
    size_t g1_lines_counter = 0;
    // keeps track of last exported pair <percent, remaining time>
    std::array<std::pair<int, int>, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)> last_exported_main;
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        last_exported_main[i] = { 0, time_in_minutes(m_time_processor.machines[i].time) };
    }

    // keeps track of last exported remaining time to next printer stop
    std::array<int, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)> last_exported_stop;
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        last_exported_stop[i] = time_in_minutes(m_time_processor.machines[i].time);
    }

    m_result.lines_ends.clear();
    // m_result.lines_ends.emplace_back(std::vector<size_t>());
    GCodeFileWriter writer(out, out_path, m_result.lines_ends, "GCode processor post process export failed.\nIs the disk full?");
    ExportLines export_line(m_result.backtrace_enabled ? ExportLines::EWriteType::ByTime : ExportLines::EWriteType::BySize,
        m_time_processor.machines, writer);
    // The line map holds an entry for each line of the file, and the first pass counted them
    export_line.reserve(m_line_id);

    // replace placeholder lines with the proper final value
    // gcode_line is in/out parameter, to reduce expensive memory allocation
    auto process_placeholders = [&](std::string& gcode_line) {
        bool processed = false;

        // remove trailing '\n'
        auto line = std::string_view(gcode_line).substr(0, gcode_line.length() - 1);

        if (line.length() > 1) {
            line = line.substr(1);
            if (line == machine_tag(ETags::First_Line_M73_Placeholder) || line == machine_tag(ETags::Last_Line_M73_Placeholder)) {
                for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
                    const TimeMachine& machine = m_time_processor.machines[i];
                    if (machine.enabled) {
                        // export pair <percent, remaining time>
                        export_line.append_line(format_line_M73_main(machine.line_m73_main_mask.c_str(),
                            (line == machine_tag(ETags::First_Line_M73_Placeholder)) ? 0 : 100,
                            (line == machine_tag(ETags::First_Line_M73_Placeholder)) ? time_in_minutes(machine.time) : 0));
                        processed = true;

                        // export remaining time to next printer stop
                        if (line == machine_tag(ETags::First_Line_M73_Placeholder) && !machine.stop_times.empty()) {
                            const int to_export_stop = time_in_minutes(machine.stop_times.front().elapsed_time);
                            export_line.append_line(format_line_M73_stop_int(machine.line_m73_stop_mask.c_str(), to_export_stop));
                            last_exported_stop[i] = to_export_stop;
                        }
                    }
                }
            } else if (line == machine_tag(ETags::Estimated_Printing_Time_Placeholder)) {
                for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
                    const TimeMachine&                  machine = m_time_processor.machines[i];
                    PrintEstimatedStatistics::ETimeMode mode    = static_cast<PrintEstimatedStatistics::ETimeMode>(i);
                    if (mode == PrintEstimatedStatistics::ETimeMode::Normal || machine.enabled) {
                        char buf[128];
                        if (!m_machine.is_bambu())
                            // Orca: compatibility with klipper_estimator
                            sprintf(buf, "; estimated printing time (%s mode) = %s\n",
                                    (mode == PrintEstimatedStatistics::ETimeMode::Normal) ? "normal" : "silent",
                                    get_time_dhms(machine.time).c_str());
                        else {
                            sprintf(buf, "; model printing time: %s; total estimated time: %s\n",
                                    get_time_dhms(machine.time - machine.prepare_time).c_str(), get_time_dhms(machine.time).c_str());
                        }
                        export_line.append_line(buf);
                    }
                }
                for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
                    const TimeMachine&                  machine = m_time_processor.machines[i];
                    PrintEstimatedStatistics::ETimeMode mode    = static_cast<PrintEstimatedStatistics::ETimeMode>(i);
                    if (mode == PrintEstimatedStatistics::ETimeMode::Normal || machine.enabled) {
                        char buf[128];
                        sprintf(buf, "; estimated first layer printing time (%s mode) = %s\n",
                                (mode == PrintEstimatedStatistics::ETimeMode::Normal) ? "normal" : "silent",
                                get_time_dhms(machine.first_layer_time).c_str());
                        export_line.append_line(buf);
                        processed = true;
                    }
                }
            }
            // Orca: write total layer number, this is used by Bambu printers only as of now
            else if (line == machine_tag(ETags::Total_Layer_Number_Placeholder)) {
                char buf[128];
                sprintf(buf, "; total layer number: %u\n", m_layer_id);
                export_line.append_line(buf);
                processed = true;
            }
        }

        return processed;
    };

    auto process_used_filament = [&](std::string& gcode_line) {
        // Prefilter for parsing speed.
        if (gcode_line.size() < 8 || gcode_line[0] != ';' || gcode_line[1] != ' ')
            return false;
        if (const char c = gcode_line[2]; c != 'f' && c != 't')
            return false;
        auto process_tag = [](std::string& gcode_line, const std::string_view tag, const std::vector<double>& values) {
            if (boost::algorithm::starts_with(gcode_line, tag)) {
                gcode_line = tag;
                char buf[1024];
                for (size_t i = 0; i < values.size(); ++i) {
                    sprintf(buf, i == values.size() - 1 ? " %.2lf\n" : " %.2lf,", values[i]);
                    gcode_line += buf;
                }
                return true;
            }
            return false;
        };

        bool ret = false;
        ret |= process_tag(gcode_line, PrintStatistics::FilamentUsedMmMask, filament_mm);
        ret |= process_tag(gcode_line, PrintStatistics::FilamentUsedGMask, filament_g);
        ret |= process_tag(gcode_line, PrintStatistics::TotalFilamentUsedGMask, { filament_total_g });
        ret |= process_tag(gcode_line, PrintStatistics::FilamentUsedCm3Mask, filament_cm3);
        ret |= process_tag(gcode_line, PrintStatistics::FilamentCostMask, filament_cost);
        ret |= process_tag(gcode_line, PrintStatistics::TotalFilamentCostMask, { filament_total_cost });
        return ret;
    };

    // Process inline placeholders (print_time_*, used_filament_length and the print statistics known only after export)
    auto process_inline_placeholders = [&](std::string& gcode_line) {
        bool processed = false;
        // Every inline placeholder contains '@', so a line without one has nothing to replace.
        if (gcode_line.find('@') == std::string::npos)
            return processed;

        auto replace_tag = [this, &gcode_line, &processed](ETags tag, const std::string& value) {
            const std::string& placeholder = machine_tag(tag);
            size_t pos = gcode_line.find(placeholder);
            while (pos != std::string::npos) {
                gcode_line.replace(pos, placeholder.length(), value);
                processed = true;
                pos = gcode_line.find(placeholder, pos + value.length());
            }
        };

        double print_time_total_sec = m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        if (print_time_total_sec < 0.0)
            print_time_total_sec = 0.0;

        int total_seconds = static_cast<int>(print_time_total_sec);
        int print_time_day = total_seconds / 86400;
        int day_remainder_seconds = total_seconds % 86400;
        int print_time_hour = day_remainder_seconds / 3600;
        int print_time_minute = (day_remainder_seconds % 3600) / 60;
        int print_time_sec = day_remainder_seconds % 60;

        double total_filament_mm = 0.0;
        for (const auto& mm : filament_mm) {
            total_filament_mm += mm;
        }

        replace_tag(ETags::Print_Time_Total_Sec_Placeholder, Slic3r::float_to_string_decimal_point(print_time_total_sec, 2));
        replace_tag(ETags::Print_Time_Day_Placeholder, std::to_string(print_time_day));
        replace_tag(ETags::Print_Time_Hour_Placeholder, std::to_string(print_time_hour));
        replace_tag(ETags::Print_Time_Minute_Placeholder, std::to_string(print_time_minute));
        replace_tag(ETags::Print_Time_Sec_Placeholder, std::to_string(print_time_sec));
        replace_tag(ETags::Used_Filament_Length_Placeholder,
                    Slic3r::float_to_string_decimal_point(total_filament_mm / 1000.0, 2)); // Convert mm to m
        // Same values as the print statistics that filename_format gets (PrintStatistics::config(), filled in by
        // update_print_estimated_stats() in GCode.cpp), which runs only after this post-processing.
        replace_tag(ETags::Normal_Print_Time_Placeholder, get_time_dhm(PrintEstimatedStatistics::ETimeMode::Normal));
        replace_tag(ETags::Silent_Print_Time_Placeholder, is_stealth_time_estimator_enabled() ?
                                                              get_time_dhm(PrintEstimatedStatistics::ETimeMode::Stealth) :
                                                              get_short_time_dhms(0));
        const double total_cost = filament_total_cost + m_print->config().time_cost.value * print_time_total_sec / 3600.0;
        replace_tag(ETags::Total_Weight_Placeholder, Slic3r::float_to_string_decimal_point(filament_total_g, 2));
        replace_tag(ETags::Total_Cost_Placeholder, Slic3r::float_to_string_decimal_point(total_cost, 2));
        replace_tag(ETags::Total_Wipe_Tower_Cost_Placeholder,
                    Slic3r::float_to_string_decimal_point(m_print->print_statistics().total_wipe_tower_cost, 2));
        replace_tag(ETags::Total_Wipe_Tower_Filament_Placeholder,
                    Slic3r::float_to_string_decimal_point(m_print->print_statistics().total_wipe_tower_filament, 2));

        return processed;
    };

    // check for temporary lines
    auto is_temporary_decoration = [](const std::string_view gcode_line) {
        // remove trailing '\n'
        assert(! gcode_line.empty());
        assert(gcode_line.back() == '\n');

        // return true for decorations which are used in processing the gcode but that should not be exported into the final gcode
        // i.e.:
        // bool ret = gcode_line.substr(0, gcode_line.length() - 1) == ";" + Layer_Change_Tag;
        // ...
        // return ret;
        return false;
    };

    // Iterators for the normal and silent cached time estimate entry recently processed, used by process_line_G1.
    auto g1_times_cache_it = Slic3r::reserve_vector<TimeMachine::G1TimesCache::const_iterator>(m_time_processor.machines.size());
    for (const auto& machine : m_time_processor.machines)
        g1_times_cache_it.emplace_back(machine.g1_times_cache.begin());

    // add lines M73 to exported gcode
    auto process_line_move = [
        // Lambdas, mostly for string formatting, all with an empty capture block.
        time_in_minutes, format_time_float, format_line_M73_main, format_line_M73_stop_int, format_line_M73_stop_float, time_in_last_minute,
        &self = std::as_const(m_time_processor),
        // Caches, to be modified
        &g1_times_cache_it, &last_exported_main, &last_exported_stop,
        // String output
        &export_line]
        (const size_t g1_lines_counter) {
        for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
            const TimeMachine& machine = self.machines[i];
            if (machine.enabled) {
                // export pair <percent, remaining time>
                // Skip all machine.g1_times_cache below g1_lines_counter.
                auto& it = g1_times_cache_it[i];
                while (it != machine.g1_times_cache.end() && it->id < g1_lines_counter)
                    ++it;
                if (it != machine.g1_times_cache.end() && it->id == g1_lines_counter) {
                    std::pair<int, int> to_export_main = { int(100.0f * it->elapsed_time / machine.time),
                                                            time_in_minutes(machine.time - it->elapsed_time) };

                    if (last_exported_main[i] != to_export_main) {
                        export_line.append_line(format_line_M73_main(machine.line_m73_main_mask.c_str(),
                            to_export_main.first, to_export_main.second), true);
                        last_exported_main[i] = to_export_main;
                    }
                    // export remaining time to next printer stop
                    auto it_stop = std::upper_bound(machine.stop_times.begin(), machine.stop_times.end(), it->elapsed_time,
                        [](float value, const TimeMachine::StopTime& t) { return value < t.elapsed_time; });
                    if (it_stop != machine.stop_times.end()) {
                        int to_export_stop = time_in_minutes(it_stop->elapsed_time - it->elapsed_time);
                        if (last_exported_stop[i] != to_export_stop) {
                            if (to_export_stop > 0) {
                                if (last_exported_stop[i] != to_export_stop) {
                                    export_line.append_line(format_line_M73_stop_int(machine.line_m73_stop_mask.c_str(), to_export_stop), true);
                                    last_exported_stop[i] = to_export_stop;
                                }
                            }
                            else {
                                bool is_last = false;
                                auto next_it = it + 1;
                                is_last |= (next_it == machine.g1_times_cache.end());

                                if (next_it != machine.g1_times_cache.end()) {
                                    auto next_it_stop = std::upper_bound(machine.stop_times.begin(), machine.stop_times.end(), next_it->elapsed_time,
                                        [](float value, const TimeMachine::StopTime& t) { return value < t.elapsed_time; });
                                    is_last |= (next_it_stop != it_stop);

                                    std::string time_float_str = format_time_float(time_in_last_minute(it_stop->elapsed_time - it->elapsed_time));
                                    std::string next_time_float_str = format_time_float(time_in_last_minute(it_stop->elapsed_time - next_it->elapsed_time));
                                    is_last |= (string_to_double_decimal_point(time_float_str) > 0. && string_to_double_decimal_point(next_time_float_str) == 0.);
                                }

                                if (is_last) {
                                    if (std::distance(machine.stop_times.begin(), it_stop) == static_cast<ptrdiff_t>(machine.stop_times.size() - 1))
                                        export_line.append_line(format_line_M73_stop_int(machine.line_m73_stop_mask.c_str(), to_export_stop), true);
                                    else
                                        export_line.append_line(format_line_M73_stop_float(machine.line_m73_stop_mask.c_str(), time_in_last_minute(it_stop->elapsed_time - it->elapsed_time)), true);

                                    last_exported_stop[i] = to_export_stop;
                                }
                            }
                        }
                    }
                }
            }
        }
    };

    // Orca: track the current layer during the post-processing pass so that preheat M104s emitted
    // for tool changes on the first layer use the correct first-layer temperature. The member
    // m_layer_id is populated during the analysis pass and ends at the total layer count, so it
    // cannot be used here — it would always select the "other layers" temperature for multi-layer
    // prints.
    unsigned int current_layer_id = 0;

    // add lines M104 to exported gcode
    auto process_line_T = [this, &export_line, &current_layer_id](const std::string& gcode_line, const size_t g1_lines_counter, const ExportLines::Backtrace& backtrace) {
        const std::string cmd = GCodeReader::GCodeLine::extract_cmd(gcode_line);

        int tool_number = -1;
        if (!parse_number(std::string_view(cmd).substr(1), tool_number)){
            // invalid T<n> command, such as the "TIMELAPSE_TAKE_FRAME" gcode, just ignore
            return;
        }
        if (cmd.size() >= 2) {
            if (tool_number != -1) {
                if (tool_number < 0 || (int)m_filament_nozzle_temp.size() <= tool_number) {
                    // found an invalid value, clamp it to a valid one
                    tool_number = std::clamp<int>(0, m_filament_nozzle_temp.size() - 1, tool_number);
                    // emit warning
                    std::string warning = _u8L("The G-code post-processor encountered an invalid tool change, maybe from custom G-code:");
                    warning += "\n> ";
                    warning += gcode_line;
                    warning += _u8L("Generated M104 lines may be incorrect.");
                    BOOST_LOG_TRIVIAL(error) << warning;
                    // Orca todo
                    if (m_print != nullptr)
                        m_print->active_step_add_warning(PrintStateBase::WarningLevel::CRITICAL, warning);
                }
                export_line.insert_lines(
                    backtrace, cmd,
                    // line inserter
                    [tool_number, this, &current_layer_id](unsigned int id, const std::vector<float>& time_diffs) {
                        // Orca: use the locally-tracked layer index (current_layer_id) rather than
                        // the stale m_layer_id from the analysis pass. current_layer_id == 0 means
                        // we haven't reached the first ;LAYER_CHANGE marker yet (e.g. tool change
                        // inside start gcode); == 1 means we are inside the first printed layer.
                        // Both cases should use the first-layer nozzle temperature.
                        const int temperature = int(current_layer_id > 1 ? m_filament_nozzle_temp[tool_number] :
                                                                         m_filament_nozzle_temp_first_layer[tool_number]);
                        // Orca: M104.1 for XL printers, I can't find the documentation for this so I copied the C++ comments from
                        // Prusa-Firmware-Buddy here
                        /**
                        * M104.1: Early Set Hotend Temperature (preheat, and with stealth mode support)
                        *
                        * This GCode is used to tell the XL printer the time estimate when a tool will be used next,
                        * so that the printer can start preheating the tool in advance.
                        *
                        * ## Parameters
                        * - `P` - <number> - time in seconds till the temperature S is required (in standard mode)
                        * - `Q` - <number> - time in seconds till the temperature S is required (in stealth mode)
                        * The rest is same as M104
                        */
                        if (this->m_is_XL_printer) {
                            std::string out = "M104.1 T" + std::to_string(tool_number);
                            if (time_diffs.size() > 0)
                                out += " P" + std::to_string(int(std::round(time_diffs[0])));
                            if (time_diffs.size() > 1)
                                out += " Q" + std::to_string(int(std::round(time_diffs[1])));
                            out += " S" + std::to_string(temperature) + "\n";
                            return out;
                        } else {
                            const int real_tool = tool_number < m_physical_extruder_map.size() ? m_physical_extruder_map[tool_number] : tool_number;
                            std::string comment = "preheat T" + std::to_string(real_tool) +
                                                " time: " + std::to_string((int) std::round(time_diffs[0])) + "s";
                            return GCodeWriter::set_temperature(temperature, this->m_flavor, false, real_tool, comment);
                        }
                    },
                    // line replacer
                    [this, tool_number](const std::string& line) {
                        if (GCodeReader::GCodeLine::cmd_is(line, "M104")) {
                            GCodeReader::GCodeLine gline;
                            GCodeReader reader;
                            reader.parse_line(line, [&gline](GCodeReader& reader, const GCodeReader::GCodeLine& l) { gline = l; });

                            float val;
                            if (gline.has_value('T', val) && gline.raw().find("cooldown") != std::string::npos) {
                                if (static_cast<int>(val) == (tool_number < m_physical_extruder_map.size() ? m_physical_extruder_map[tool_number] : tool_number))
                                    return std::string("; removed M104\n");
                            }
                        }
                        return line;
                    }
                );
            }
        }
    };

    // Orca: freshly collect SKIPPABLE ranges each post-process pass. The ranges are stored on the
    // member (rather than a local) so the injection pass can consume them, hence the clear here to
    // avoid stale ranges on re-invocation.
    m_skippable_blocks.clear();

    unsigned int line_id = 0;
    // Backtrace data for Tx gcode lines
    const ExportLines::Backtrace backtrace_T = { m_preheat_time, m_preheat_steps };
    // In case there are multiple sources of backtracing, keeps track of the longest backtrack time needed
    // to flush the backtrace cache accordingly
    float max_backtrace_time = 120.0f;

    // First-pass usage-block builder. Reconstructs, from the emitted g-code, which filament/extruder
    // is active over each output-line span so the pre-heat injector can locate idle-hotend windows.
    // Gated behind m_enable_pre_heating: the byte-frozen fleet (X1/P1/A1/H2S, which never set the
    // flag) runs none of this. It is pure data construction — it only fills m_filament_blocks /
    // m_extruder_blocks / m_machine_*_gcode_*_line_id and never touches the exported g-code, so even
    // the enable_pre_heating fleet stays byte-identical (nothing reads the blocks until the injection
    // pass). The wipe tower emits the NOZZLE_CHANGE_* (ramming) and CP_TOOLCHANGE_WIPE markers this
    // builder keys off; the MACHINE_*_GCODE_* markers come from the machine g-code templates.
    m_filament_blocks.clear();
    m_extruder_blocks.clear();
    m_machine_start_gcode_end_line_id = (unsigned int) (-1);
    m_machine_end_gcode_start_line_id = (unsigned int) (-1);
    // the first use of an extruder emits no nozzle-change tag, so seed a dummy leading block
    if (m_enable_pre_heating)
        m_extruder_blocks.push_back(ExtruderPreHeating::ExtruderUsageBlcok());
    // Resolve the concrete layer-aware grouping: get_nozzle_id/get_extruder_id are not on the base
    // interface. May be null on slicing paths that never populated it, in which case the builder
    // degrades to empty blocks (every dereference below is nil-guarded).
    auto layered_ngr = std::dynamic_pointer_cast<MultiNozzleUtils::LayeredNozzleGroupResult>(m_result.nozzle_group_result);
    ExtruderPreHeating::ExtruderUsageBlcok temp_construct_block; // constructed, then pushed after init
    std::optional<int> rack_initial_filament;
    unsigned int rack_change_start_id = 0;

    // Append a per-filament usage block at a filament change.
    auto handle_filament_change = [&](int filament_id, int cur_line_id, int nozzle_id) {
        if (m_handle_hotend_as_extruder && static_cast<size_t>(filament_id) >= m_result.filaments_count)
            return;
        // Skip filament changes emitted inside the machine start / end gcode. One forward pass assigns
        // the tag ids and tests them in the same loop, so inside the start gcode the end tag is unseen
        // and the id still holds the sentinel. That is why the first clause tests == and the second !=.
        if (m_machine_start_gcode_end_line_id == (unsigned int) (-1)) {
            if (m_handle_hotend_as_extruder)
                rack_initial_filament = filament_id;
            return;
        }
        if (m_machine_end_gcode_start_line_id != (unsigned int) (-1) && (unsigned int) (cur_line_id) > m_machine_end_gcode_start_line_id)
            return;
        if (!m_filament_blocks.empty())
            m_filament_blocks.back().upper_gcode_id = cur_line_id;
        if (nozzle_id == -1 && layered_ngr)
            nozzle_id = layered_ngr->get_nozzle_id(filament_id, current_layer_id);
        int extruder_id = 0;
        if (layered_ngr) {
            // Orca: nil-guard the optional nozzle lookup.
            if (auto nozzle_info = layered_ngr->get_nozzle_from_id(nozzle_id))
                extruder_id = nozzle_info->extruder_id;
        }
        m_filament_blocks.emplace_back(filament_id, extruder_id, nozzle_id, cur_line_id, (unsigned int) (-1));
    };

    // Parse a "; NOZZLE_CHANGE_* OF<of> NF<nf> ON<on> NN<nn>" line. The get_nozzle_from_id optional
    // is nil-guarded here.
    auto handle_nozzle_change_line = [&](const std::string& line, int& old_filament, int& next_filament, int& extruder_id, int gcode_id, int& old_nozzle_id, int& new_nozzle_id) -> bool {
        std::regex re(R"(OF(\d+)\s+NF(\d+)\s+ON(\d+)\s+NN(\d+))");
        std::smatch match;
        if (!std::regex_search(line, match, re))
            return false;
        old_filament  = std::stoi(match[1]);
        next_filament = std::stoi(match[2]);
        old_nozzle_id = std::stoi(match[3]);
        new_nozzle_id = std::stoi(match[4]);
        std::optional<MultiNozzleUtils::NozzleInfo> nozzle_info;
        if (layered_ngr)
            nozzle_info = layered_ngr->get_nozzle_from_id(new_nozzle_id);
        extruder_id = nozzle_info ? nozzle_info->extruder_id : -1;
        return true;
    };

    // Parse a "; CP_TOOLCHANGE_WIPE CT<contact> [FL<first_layer>]" line.
    auto handle_toolchange_wipe_line = [](const std::string& line, bool& is_contact, bool& is_first_layer) -> bool {
        std::regex re(R"(CT(\d)(?:\s+FL(\d))?)");
        std::smatch match;
        if (!std::regex_search(line, match, re))
            return false;
        is_contact     = std::stoi(match[1]) != 0;
        is_first_layer = match[2].matched ? std::stoi(match[2]) != 0 : false;
        return true;
    };

    // Inspect one output line and update the usage-block state. Called only when m_enable_pre_heating;
    // never modifies gcode_line.
    auto build_usage_blocks = [&](const std::string& gcode_line, int line_id) {
        using GLine = GCodeReader::GCodeLine;
        // leading-whitespace count (GCodeReader::skip_whitespaces is private; is_whitespace == space|tab)
        size_t skips = 0;
        while (skips < gcode_line.size() && (gcode_line[skips] == ' ' || gcode_line[skips] == '\t'))
            ++skips;

        // whole-line machine start / end gcode markers
        if (gcode_line.size() > 1 && gcode_line.front() == ';') {
            std::string_view tag(gcode_line);
            while (!tag.empty() && (tag.back() == '\n' || tag.back() == '\r'))
                tag.remove_suffix(1);
            tag.remove_prefix(1); // strip leading ';'
            if (tag == Machine_Start_GCode_End_Tag) {
                m_machine_start_gcode_end_line_id = line_id;
                if (rack_initial_filament)
                    handle_filament_change(*rack_initial_filament, line_id, -1);
                return;
            }
            if (tag == Machine_End_GCode_Start_Tag) { m_machine_end_gcode_start_line_id = line_id; return; }
            if (m_handle_hotend_as_extruder && tag == Filament_Change_GCode_Start_Tag) {
                rack_change_start_id = line_id;
                return;
            }
            if (m_handle_hotend_as_extruder && tag == Filament_Change_GCode_End_Tag && rack_change_start_id != 0) {
                m_skippable_blocks.emplace_back(rack_change_start_id, line_id);
                rack_change_start_id = 0;
                return;
            }
        }

        // filament-change commands: T<fid>, ;VT<fid>, M1020 S<fid>, each optionally " H<nozzle_id>"
        if (GLine::cmd_starts_with(gcode_line, "T")) {
            std::istringstream str(gcode_line.substr(skips + 1)); // skip whitespace and 'T'
            int fid;
            str >> fid;
            if (!str.fail() && 0 <= fid && fid < 255) {
                int nozzle_id = -1; char param;
                while (str >> param) { if (param == 'H') { if (!(str >> nozzle_id)) BOOST_LOG_TRIVIAL(warning) << "Invalid nozzle id format in T command: " << gcode_line; break; } }
                handle_filament_change(fid, line_id, nozzle_id);
            }
            return;
        }
        if (GLine::cmd_starts_with(gcode_line, ";VT")) {
            std::istringstream str(gcode_line.substr(skips + 3)); // skip whitespace and ";VT"
            int fid;
            str >> fid;
            if (!str.fail() && 0 <= fid && fid < 255) {
                int nozzle_id = -1; char param;
                while (str >> param) { if (param == 'H') { if (!(str >> nozzle_id)) BOOST_LOG_TRIVIAL(warning) << "Invalid nozzle id format in VT command: " << gcode_line; break; } }
                handle_filament_change(fid, line_id, nozzle_id);
            }
            return;
        }
        if (GLine::cmd_starts_with(gcode_line, "M1020")) {
            size_t s_pos = gcode_line.find('S');
            if (s_pos != std::string::npos) {
                std::istringstream str(gcode_line.substr(s_pos + 1));
                int fid;
                str >> fid;
                if (!str.fail() && 0 <= fid && fid < 255) {
                    int nozzle_id = -1; char param;
                    while (str >> param) { if (param == 'H') { if (!(str >> nozzle_id)) BOOST_LOG_TRIVIAL(warning) << "Invalid nozzle id format in M1020 command: " << gcode_line; break; } }
                    handle_filament_change(fid, line_id, nozzle_id);
                }
            }
            return;
        }

        // extruder usage blocks are delimited by the NOZZLE_CHANGE_START/END markers
        if (GLine::cmd_starts_with(gcode_line, (std::string(";") + Nozzle_Change_Start_Tag).c_str())) {
            int prev_filament{-1}, next_filament{-1}, extruder_id{-1}, prev_nozzle_id{-1}, next_nozzle_id{-1};
            handle_nozzle_change_line(gcode_line, prev_filament, next_filament, extruder_id, line_id, prev_nozzle_id, next_nozzle_id);
            if (!m_extruder_blocks.empty())
                m_extruder_blocks.back().initialize_step_2(line_id);
            return;
        }
        if (GLine::cmd_starts_with(gcode_line, (std::string(";") + Nozzle_Change_End_Tag).c_str())) {
            int prev_filament{-1}, next_filament{-1}, extruder_id{-1}, prev_nozzle_id{-1}, next_nozzle_id{-1};
            handle_nozzle_change_line(gcode_line, prev_filament, next_filament, extruder_id, line_id, prev_nozzle_id, next_nozzle_id);
            if (!m_extruder_blocks.empty())
                m_extruder_blocks.back().initialize_step_3(line_id, prev_filament, line_id, prev_nozzle_id);
            temp_construct_block.initialize_step_1(extruder_id, line_id, next_filament, next_nozzle_id);
            m_extruder_blocks.emplace_back(temp_construct_block);
            temp_construct_block.reset();
            return;
        }
        // CP_TOOLCHANGE_WIPE records whether the upcoming tower wipe contacts the model / is on the
        // first layer, which later suppresses pre-cooling before the tower.
        if (GLine::cmd_starts_with(gcode_line, (std::string(";") + Toolchange_Wipe_Tag).c_str())) {
            bool is_contact = false, is_first_layer = false;
            handle_toolchange_wipe_line(gcode_line, is_contact, is_first_layer);
            if (!m_extruder_blocks.empty())
                m_extruder_blocks.back().ignore_cooling_before_tower = is_contact || is_first_layer;
            return;
        }
    };

    {
        // Read the input stream 64kB at a time, extract lines and process them.
        std::vector<char> buffer(65536 * 10, 0);
        // Line buffer.
        assert(gcode_line.empty());
        for (;;) {
            size_t cnt_read = ::fread(buffer.data(), 1, buffer.size(), in.f);
            if (::ferror(in.f))
                throw Slic3r::RuntimeError(_u8L("G-code processor post-process export failed.\nError while reading from file.\n"));
            bool eof       = cnt_read == 0;
            auto it        = buffer.begin();
            auto it_bufend = buffer.begin() + cnt_read;
            // Every inline placeholder contains '@'.
            const bool copy_moves = export_line.writes_directly() && ::memchr(buffer.data(), '@', cnt_read) == nullptr &&
                                    ::memchr(buffer.data(), '\r', cnt_read) == nullptr;
            while (it != it_bufend || (eof && ! gcode_line.empty())) {
                // Orca: most lines are moves that stay as they are, so they skip the line buffer and the checks below.
                if (copy_moves && gcode_line.empty() && it_bufend - it > 3 && it[0] == 'G' && (it[1] == '0' || it[1] == '1') && it[2] == ' ') {
                    const char* line = &*it;
                    if (const void* eol = ::memchr(line, '\n', it_bufend - it); eol != nullptr) {
                        const size_t length = static_cast<const char*>(eol) - line + 1;
                        ++line_id;
                        export_line.append_unchanged_line({line, length});
                        // add lines M73 where needed
                        process_line_move(g1_lines_counter++);
                        it += length;
                        continue;
                    }
                }
                // Find end of line.
                bool eol    = false;
                auto it_end = it;
                for (; it_end != it_bufend && ! (eol = *it_end == '\r' || *it_end == '\n'); ++ it_end) ;
                // End of line is indicated also if end of file was reached.
                eol |= eof && it_end == it_bufend;
                gcode_line.insert(gcode_line.end(), it, it_end);

                it = it_end;
                // append EOL.
                if (it != it_bufend && *it == '\r') {
                    gcode_line += *it++;
                }
                if (it != it_bufend && *it == '\n') {
                    gcode_line += *it++;
                }

                if (eol) {
                    ++line_id;
                    const unsigned int internal_g1_lines_counter = export_line.update(gcode_line, g1_lines_counter);
                    // Orca: track the current layer for preheat temperature selection.
                    // The line is ";" + reserved_tag(Layer_Change) + EOL; match it independent of
                    // BBL vs. compatible flavor (which differ in the tag text).
                    if (gcode_line.size() > 1 && gcode_line.front() == ';') {
                        std::string_view tag_line(gcode_line);
                        // strip trailing CR/LF
                        while (!tag_line.empty() && (tag_line.back() == '\n' || tag_line.back() == '\r'))
                            tag_line.remove_suffix(1);
                        // strip leading ';'
                        tag_line.remove_prefix(1);
                        if (tag_line == machine_tag(ETags::Layer_Change))
                            ++current_layer_id;
                        // Collect [start,end] output-line-id ranges of each SKIPPABLE region for the
                        // pre-heat injector. The `!empty()` guard on END avoids dereferencing .back()
                        // on an empty vector. The shipping time_lapse_gcode template emits SKIPPABLE_*
                        // fleet-wide, so this records ~100 ranges per timelapse-on slice; output stays
                        // byte-identical because it only records line-ids (comment lines pass through
                        // unmodified) and nothing reads the ranges until the injection pass.
                        else if (tag_line == Skippable_Start_Tag)
                            m_skippable_blocks.emplace_back(line_id, 0);
                        else if (tag_line == Skippable_End_Tag && !m_skippable_blocks.empty())
                            m_skippable_blocks.back().second = line_id;
                    }
                    // Build the first-pass usage blocks off the raw line (before any placeholder
                    // replacement/clear below). Gated on m_enable_pre_heating so the byte-frozen fleet
                    // executes nothing; pure data construction, so the output is untouched regardless.
                    if (m_enable_pre_heating)
                        build_usage_blocks(gcode_line, line_id);
                    // replace placeholder lines
                    bool processed = process_placeholders(gcode_line);
                    if (processed)
                        gcode_line.clear();
                    if (!processed)
                        processed = process_used_filament(gcode_line);
                    if (!gcode_line.empty())
                        process_inline_placeholders(gcode_line);
                    if (!processed && !is_temporary_decoration(gcode_line)) {
                        if (GCodeReader::GCodeLine::cmd_is(gcode_line, "G0") || GCodeReader::GCodeLine::cmd_is(gcode_line, "G1")) {
                            export_line.append_line(gcode_line);
                            // add lines M73 where needed
                            process_line_move(g1_lines_counter++);
                            gcode_line.clear();
                        }
                        else if (GCodeReader::GCodeLine::cmd_is(gcode_line, "G2") || GCodeReader::GCodeLine::cmd_is(gcode_line, "G3")) {
                            export_line.append_line(gcode_line);
                            // add lines M73 where needed
                            process_line_move(g1_lines_counter + internal_g1_lines_counter);
                            g1_lines_counter += (1 + internal_g1_lines_counter);
                            gcode_line.clear();
                        }
                        else if (GCodeReader::GCodeLine::cmd_is(gcode_line, "G28")) {
                            ++g1_lines_counter;
                        }
                        else if (m_result.backtrace_enabled && GCodeReader::GCodeLine::cmd_starts_with(gcode_line, "T")) {
                            // add lines M104 where needed
                            process_line_T(gcode_line, g1_lines_counter, backtrace_T);
                            max_backtrace_time = std::max(max_backtrace_time, backtrace_T.time);
                        }
                    }

                    if (!gcode_line.empty())
                        export_line.append_line(gcode_line);
                    export_line.write(1.1f * max_backtrace_time);
                    gcode_line.clear();
                }
            }
            if (eof)
                break;
        }
    }

    // Close out the usage blocks after the stream. The trailing filament block runs to the end-gcode
    // start; the seeded first extruder block gets its start filled from the first filament, and the
    // open last extruder block is completed with the trailing filament/nozzle. Gated + pure data —
    // no effect on the exported g-code.
    if (m_enable_pre_heating) {
        if (!m_filament_blocks.empty())
            m_filament_blocks.back().upper_gcode_id = m_machine_end_gcode_start_line_id;

        if (!m_extruder_blocks.empty()) {
            int first_filament = 0;
            int last_filament  = 0;
            if (!m_filament_blocks.empty()) {
                first_filament = m_filament_blocks.front().filament_id;
                last_filament  = m_filament_blocks.back().filament_id;
            }
            {
                int extruder_id = -1;
                std::optional<MultiNozzleUtils::NozzleInfo> nozzle_info;
                if (layered_ngr)
                    nozzle_info = layered_ngr->get_first_nozzle_for_filament(first_filament);
                if (nozzle_info)
                    extruder_id = nozzle_info->extruder_id;
                int start_nozzle_id = nozzle_info ? nozzle_info->group_id : -1;
                m_extruder_blocks.front().initialize_step_1(extruder_id, m_machine_start_gcode_end_line_id, first_filament, start_nozzle_id);
            }
            m_extruder_blocks.back().initialize_step_2(m_machine_end_gcode_start_line_id);
            int last_nozzle_id = -1;
            if (!m_filament_blocks.empty())
                last_nozzle_id = m_filament_blocks.back().nozzle_id;
            m_extruder_blocks.back().initialize_step_3(m_machine_end_gcode_start_line_id, last_filament, m_machine_end_gcode_start_line_id, last_nozzle_id);
        }
    }

    export_line.flush();

    out.close();
    in.close();

    const std::string result_filename = m_result.filename;
    export_line.synchronize_moves(m_result);

    // Rebase the first-pass usage/skippable blocks + the machine start/end gcode line ids from the
    // pre-M73 input-line-id space into the final output-line-id space, so they share one coordinate
    // system with the moves (whose gcode_ids synchronize_moves() just rebased) and with the
    // second-pass line_id. This is the block-side counterpart to synchronize_moves, which does the
    // same rebasing for the moves. Gated on m_enable_pre_heating so the byte-frozen fleet skips it
    // entirely; on the flag-true fleet it writes only the (inert) block members, so the emitted
    // g-code is unaffected either way.
    if (m_enable_pre_heating) {
        auto remap = [&export_line](unsigned int& id) { id = export_line.remap_gcode_id(id); };
        for (auto& b : m_filament_blocks) {
            remap(b.lower_gcode_id);
            remap(b.upper_gcode_id);
        }
        for (auto& b : m_extruder_blocks) {
            remap(b.start_id);
            remap(b.end_id);
            remap(b.post_extrusion_start_id);
            remap(b.post_extrusion_end_id);
        }
        for (auto& b : m_skippable_blocks) {
            remap(b.first);
            remap(b.second);
        }
        if (m_handle_hotend_as_extruder) {
            // Merge overlapping ranges so thermal commands can be moved outside every protected macro.
            std::sort(m_skippable_blocks.begin(), m_skippable_blocks.end());
            size_t count = 0;
            for (const auto& block : m_skippable_blocks) {
                if (block.second < block.first)
                    continue;
                if (count && block.first <= m_skippable_blocks[count - 1].second)
                    m_skippable_blocks[count - 1].second = std::max(m_skippable_blocks[count - 1].second, block.second);
                else
                    m_skippable_blocks[count++] = block;
            }
            m_skippable_blocks.resize(count);
        }
        remap(m_machine_start_gcode_end_line_id);
        remap(m_machine_end_gcode_start_line_id);
    }

    if (rename_file(out_path, result_filename))
        // TRN %1% is the temporary file path, %2% the output file path.
        throw Slic3r::RuntimeError(Slic3r::format(_u8L("Failed to rename the output G-code file from %1% to %2%.\nIs %1% locked?"),
                                                  out_path, result_filename) + '\n');
}

// Additive second file-rewrite pass for the pre-heat/pre-cool injector. The single-pass
// run_post_process (M73 / filament stats / ActualSpeedMove / Backtrace / machine_tool_change_time /
// is_final EOF hardening) is left untouched; this pass runs AFTER it, reads the finished g-code back,
// and splices the injector's InsertedLinesMap (keyed on the final output line id) after the matching
// lines, then re-shifts every move's gcode_id by the inserted-line count before it (see
// handle_offsets_of_second_process). It runs only when m_enable_pre_heating — the byte-frozen fleet
// (X1/P1/A1/H2S) never sets the flag, so it never enters this pass. The PreCoolingInjector (below)
// fills the map; when the injector produces no lines (no idle windows / no usage blocks) the map is
// empty and the pass is a byte-for-byte identity rewrite of the finished file.
void GCodeProcessor::run_second_pass_injection()
{
    // The ordered map of M632/M400/M104/M633 lines to splice into the finished g-code, keyed on the
    // final output line id. Populated by the PreCoolingInjector below. If the injector produces
    // nothing (no idle windows / no usage blocks), the map stays empty and the rewrite below is a
    // byte-for-byte identity pass.
    TimeProcessor::InsertedLinesMap inserted_operation_lines;

    // Rack printers, as Bambu Studio: tell the printer after each filament change how many are left ("M73 E<n>").
    if (m_handle_hotend_as_extruder) {
        int total_filament_changes = 0;
        int curr_filament          = -1;
        for (const auto &fb : m_filament_blocks) {
            if (curr_filament != -1 && curr_filament != fb.filament_id)
                ++ total_filament_changes;
            curr_filament = fb.filament_id;
        }
        curr_filament = -1;
        int filament_change_num = 0;
        for (const auto &fb : m_filament_blocks) {
            if (curr_filament != -1 && curr_filament != fb.filament_id) {
                ++ filament_change_num;
                inserted_operation_lines[fb.lower_gcode_id].emplace_back(
                    "M73 E" + std::to_string(total_filament_changes - filament_change_num) + "\n",
                    TimeProcessor::InsertLineType::FilamentChangePredict);
            }
            curr_filament = fb.filament_id;
        }
    }

    // The enable_pre_heating orchestration block. Build the injector from the reconciled first-pass
    // usage/skippable blocks (now in the final output-line-id space, sharing one coordinate with the
    // moves' synchronized gcode_ids) and the per-move time substrate, then have it populate
    // inserted_operation_lines. Runs under the same m_enable_pre_heating gate finalize() already
    // applied, so the byte-frozen fleet (X1/P1/A1/H2S) never reaches here.
    {
        // Pick the active time mode (Normal/Stealth) whose move.time[] the injector reads.
        int valid_machine_id = 0;
        for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
            if (m_time_processor.machines[i].enabled) {
                valid_machine_id = (int) i;
                break;
            }
        }
        // Reach the concrete layer-aware grouping (get_nozzle_from_id / is_support_dynamic_nozzle_map
        // are not on the base interface). Orca: nil-guard it — on a slicing path that never populated
        // the grouping, skip injection → empty map → identity rewrite. The shared_ptr local keeps the
        // object alive for the injector's const ref.
        auto layered_ngr = std::dynamic_pointer_cast<MultiNozzleUtils::LayeredNozzleGroupResult>(m_result.nozzle_group_result);
        if (layered_ngr) {
            constexpr float inject_time_threshold = 0.f; // threshold hardcoded to 0
            // Orca: nozzle temps are stored as float (ExtruderTemps) but the injector signature takes
            // std::vector<int>, so convert to int locals that outlive the injector (they are
            // int-valued floats — see apply_config).
            std::vector<int> filament_nozzle_temps(m_filament_nozzle_temp.begin(), m_filament_nozzle_temp.end());
            std::vector<int> filament_nozzle_temps_initial(m_filament_nozzle_temp_first_layer.begin(), m_filament_nozzle_temp_first_layer.end());
            // filament_max_temperature_drop_when_ec is inert (default {0}, never read by the injector);
            // pass the same inert default (the config is registered but unwired).
            const std::vector<double> filament_max_temperature_drop_when_ec{ 0.f };

            // Orca: MoveVertex.time[mode] stores the per-move DURATION (calculate_time: `= block_time`),
            // but the injector's algorithm reads move.time[] as CUMULATIVE print time (idle-window gap =
            // upper.time - prev(lower).time; heating_start back-solve = upper.time - delta/rate). Build a
            // cumulative view of the active mode IN PLACE (prefix-sum in gcode-id/move order — moves are
            // sorted by gcode_id), run the injector, then RESTORE the per-move durations so every
            // downstream consumer (and the byte output) is unperturbed. Only the single active-mode
            // column is touched.
            std::vector<float> saved_time;
            saved_time.reserve(m_result.moves.size());
            {
                float acc = 0.f;
                for (auto& mv : m_result.moves) {
                    saved_time.push_back(mv.time[valid_machine_id]);
                    acc += mv.time[valid_machine_id];
                    mv.time[valid_machine_id] = acc;
                }
            }

            PreCoolingInjector injector(
                m_result.moves,
                m_filament_types,
                *layered_ngr,
                filament_nozzle_temps,
                filament_nozzle_temps_initial,
                m_physical_extruder_map,
                valid_machine_id,
                inject_time_threshold,
                m_handle_hotend_as_extruder,
                m_has_filament_switcher,
                m_filament_pre_cooling_temp,
                m_hotend_cooling_rate,
                m_hotend_cooling_rate_on_rack,
                m_hotend_heating_rate,
                m_skippable_blocks,
                m_extruder_max_nozzle_count,
                m_filament_preheat_temperature_delta,
                filament_max_temperature_drop_when_ec,
                m_machine_start_gcode_end_line_id,
                m_machine_end_gcode_start_line_id,
                m_result.extruder_types,
                m_nozzle_diameter);
            injector.set_min_temperature_when_ec(m_min_temperature_when_ec);
            injector.build_extruder_free_blocks(m_filament_blocks, m_extruder_blocks);
            injector.process_pre_cooling_and_heating(inserted_operation_lines);

            // Restore the per-move durations (leave the moves exactly as run_post_process produced them).
            for (size_t i = 0; i < m_result.moves.size(); ++i)
                m_result.moves[i].time[valid_machine_id] = saved_time[i];
        }
    }

    FilePtr in{ boost::nowide::fopen(m_result.filename.c_str(), "rb") };
    if (in.f == nullptr)
        throw Slic3r::RuntimeError(_u8L("G-code processor pre-heat injection pass failed.\nCannot open file for reading.\n"));

    const std::string out_path = m_result.filename + ".preheat";
    FilePtr out{ boost::nowide::fopen(out_path.c_str(), "wb") };
    if (out.f == nullptr)
        throw Slic3r::RuntimeError(_u8L("G-code processor pre-heat injection pass failed.\nCannot open file for writing.\n"));

    // The rewrite may shift byte positions (once the injector inserts lines), so rebuild lines_ends from scratch.
    // With an empty map the scanned '\n' offsets reproduce the current lines_ends exactly.
    m_result.lines_ends.clear();
    GCodeFileWriter writer(out, out_path, m_result.lines_ends, "GCode processor pre-heat injection pass failed.\nIs the disk full?\n");

    // Orca: read/split lines with EOL-preserving semantics (keep the original \r and \n bytes, and
    // synthesize no trailing newline). This is required for the empty-map identity: normalizing every
    // line ending to "\n" would not be byte-identical if the finished file used \r\n or lacked a
    // final newline.
    std::string gcode_line;
    unsigned int line_id = 0;
    auto op_it = inserted_operation_lines.begin();
    std::vector<char> buffer(65536 * 10, 0);
    for (;;) {
        size_t cnt_read = ::fread(buffer.data(), 1, buffer.size(), in.f);
        if (::ferror(in.f))
            throw Slic3r::RuntimeError(_u8L("G-code processor pre-heat injection pass failed.\nError while reading from file.\n"));
        bool eof       = cnt_read == 0;
        auto it        = buffer.begin();
        auto it_bufend = buffer.begin() + cnt_read;
        while (it != it_bufend || (eof && !gcode_line.empty())) {
            bool eol    = false;
            auto it_end = it;
            for (; it_end != it_bufend && !(eol = *it_end == '\r' || *it_end == '\n'); ++it_end);
            eol |= eof && it_end == it_bufend;
            gcode_line.insert(gcode_line.end(), it, it_end);
            it = it_end;
            if (it != it_bufend && *it == '\r')
                gcode_line += *it++;
            if (it != it_bufend && *it == '\n')
                gcode_line += *it++;
            if (eol) {
                ++line_id;
                // Splice any injector lines registered at this output line id. They are appended to the
                // end of the current line's text (which already carries its EOL), so they land AFTER
                // this line. PlaceholderReplace / TimePredict / ExtruderChangePredict are handled in the
                // first pass and skipped here.
                if (op_it != inserted_operation_lines.end() && line_id == op_it->first) {
                    for (const auto& elem : op_it->second) {
                        switch (elem.second) {
                        case TimeProcessor::InsertLineType::PreCooling:
                        case TimeProcessor::InsertLineType::PreHeating:
                        case TimeProcessor::InsertLineType::FilamentChangePredict:
                            gcode_line += elem.first;
                            break;
                        default:
                            break;
                        }
                    }
                    ++op_it;
                }
                writer.append(gcode_line);
                gcode_line.clear();
            }
        }
        if (eof)
            break;
    }
    writer.flush();

    out.close();
    in.close();

    // Re-shift the moves by the inserted-line counts (no-op with an empty map).
    handle_offsets_of_second_process(inserted_operation_lines);

    if (rename_file(out_path, m_result.filename))
        // TRN %1% is the temporary file path, %2% the output file path.
        throw Slic3r::RuntimeError(Slic3r::format(_u8L("Failed to rename the output G-code file from %1% to %2%.\nIs %1% locked?"),
                                                  out_path, m_result.filename) + '\n');
}

// Every move whose gcode_id sits at or after an inserted line is pushed down by the running count of
// injector lines inserted before it.
void GCodeProcessor::handle_offsets_of_second_process(const TimeProcessor::InsertedLinesMap& inserted_operation_lines)
{
    int total_offset = 0;
    auto iter = inserted_operation_lines.begin();
    for (GCodeProcessorResult::MoveVertex& move : m_result.moves) {
        while (iter != inserted_operation_lines.end() && iter->first < move.gcode_id) {
            total_offset += static_cast<int>(iter->second.size());
            ++iter;
        }
        move.gcode_id += total_offset;
    }
}

// The pre-cool / pre-heat injection engine. See the class comment in the header. The methods populate
// a TimeProcessor::InsertedLinesMap (keyed on the final output line id) that run_second_pass_injection
// splices into the finished g-code.

// Group the free-blocks per extruder; for each, always pre-cool, and pre-heat all-but-the-last; derive
// curr/target temps from the filament nozzle temps +/- filament_preheat_temperature_delta; apply the
// X2D mixed-extruder-type workaround.
void GCodeProcessor::PreCoolingInjector::process_pre_cooling_and_heating(TimeProcessor::InsertedLinesMap& inserted_operation_lines)
{
    if (handle_hotend_as_extruder &&
        (machine_end_gcode_start_id == std::numeric_limits<unsigned int>::max() ||
         machine_start_gcode_end_id >= machine_end_gcode_start_id))
        return;
    bool is_multiple_nozzle = std::any_of(extruder_max_nozzle_count.begin(), extruder_max_nozzle_count.end(), [](auto& elem) { return elem > 1; });
    (void) is_multiple_nozzle; // computed but currently unused here
    auto get_nozzle_temp = [this](int filament_id, bool is_first_layer, bool from_or_to, bool consider_preheat_temperature_delta) {
        if (filament_id == -1)
            return handle_hotend_as_extruder ? 0 : (from_or_to ? 140 : 0);
        const auto& temperatures = is_first_layer ? filament_nozzle_temps_initial_layer : filament_nozzle_temps;
        if (handle_hotend_as_extruder && static_cast<size_t>(filament_id) >= temperatures.size())
            return 0;
        const double temp = temperatures[filament_id];
        if (consider_preheat_temperature_delta) {
            if (handle_hotend_as_extruder) {
                const double delta = static_cast<size_t>(filament_id) < filament_preheat_temperature_delta.size()
                    ? filament_preheat_temperature_delta[filament_id] : 0.0;
                return temp > 0 && std::isfinite(delta) ? (int) std::clamp(temp - delta, 0.0, temp) : 0;
            }
            return (int) (temp - filament_preheat_temperature_delta[filament_id]);
        }
        else
            return (int) (temp);
    };

    // Temporary workaround for X2D: when extruder types are mixed (e.g. DirectDrive + Bowden),
    // limit pre-heating target to avoid overshooting on the slower-responding extruder.
    bool has_mixed_extruder_types = extruder_types.size() > 1 &&
        std::adjacent_find(extruder_types.begin(), extruder_types.end(), std::not_equal_to<>()) != extruder_types.end();
    // Temporary workaround for X2D: Use the first nozzle diameter to determine the temp offset: 40 for large nozzles (0.6/0.8), 20 for others
    float first_nozzle_dia = nozzle_diameter.empty() ? 0.4 : nozzle_diameter.front();
    float switcher_temp_offset = (first_nozzle_dia >= 0.6 - EPSILON) ? 40.f : 20.f;

    std::map<int, std::vector<ExtruderFreeBlock>> per_extruder_free_blocks;

    for (auto& block : m_extruder_free_blocks)
        per_extruder_free_blocks[block.extruder_id].emplace_back(block);

    for (auto& elem : per_extruder_free_blocks) {
        auto& extruder_free_blcoks = elem.second;
        for (auto iter = extruder_free_blcoks.begin(); iter != extruder_free_blcoks.end(); ++iter) {
            bool is_end = std::next(iter) == extruder_free_blcoks.end();
            bool apply_pre_cooling = !handle_hotend_as_extruder || iter->last_filament_id >= 0;
            bool apply_pre_heating = !is_end;
            // Studio's PVA presets disable rack preheating.
            if (handle_hotend_as_extruder && static_cast<size_t>(iter->next_filament_id) < filament_types.size() &&
                filament_types[iter->next_filament_id] == "PVA")
                apply_pre_heating = false;
            float curr_temp = get_nozzle_temp(iter->last_filament_id, false, true, false);
            float target_temp = get_nozzle_temp(iter->next_filament_id, false, false, !iter->ignore_cooling_before_tower);
            // X2D temporary workaround: only apply temp offset when extruder types are mixed
            if (has_filament_switcher && has_mixed_extruder_types && apply_pre_heating) {
                float print_temp = get_nozzle_temp(iter->next_filament_id, false, false, false);
                target_temp = std::min(target_temp, print_temp - switcher_temp_offset);
            }
            if (handle_hotend_as_extruder) {
                apply_pre_cooling &= curr_temp > 0;
                apply_pre_heating &= target_temp > 0;
            }
            inject_cooling_heating_command(inserted_operation_lines, *iter, curr_temp, target_temp, apply_pre_cooling, apply_pre_heating);
        }
    }
}

// A single extruder-usage block (or none) means the print stays on one extruder, so the idle windows
// are between per-filament usages; otherwise the print switches extruders and the idle windows are
// between per-extruder usages.
void GCodeProcessor::PreCoolingInjector::build_extruder_free_blocks(const std::vector<ExtruderPreHeating::FilamentUsageBlock>& filament_usage_blocks, const std::vector<ExtruderPreHeating::ExtruderUsageBlcok>& extruder_usage_blocks)
{
    if (handle_hotend_as_extruder || extruder_usage_blocks.size() <= 1)
        build_by_filament_blocks(filament_usage_blocks);
    else
        build_by_extruder_blocks(extruder_usage_blocks);

    if (handle_hotend_as_extruder) {
        // As Bambu Studio's attach_nc_bounds_if_gap_crosses_nozzle_change(): a parked hotend pre-heats to the full
        // print temperature. Only a nozzle change on the prime tower hands a cold nozzle over to the filament and
        // may stop the pre-heat short by filament_preheat_temperature_delta, and only when that nozzle change
        // happens inside this idle gap and opens the occupancy the filament resumes in.
        for (ExtruderFreeBlock &idle : m_extruder_free_blocks) {
            idle.ignore_cooling_before_tower = true;
            // The block spans from the end of the previous usage of the filament to the start of its next one.
            const unsigned int prev_upper_gcode_id = idle.free_lower_gcode_id;
            const unsigned int next_lower_gcode_id = idle.free_upper_gcode_id;
            // The filament left its hotend at a nozzle change: the cool-down starts there, not at the T command.
            const auto prev = std::find_if(filament_usage_blocks.begin(), filament_usage_blocks.end(),
                [&idle, prev_upper_gcode_id](const ExtruderPreHeating::FilamentUsageBlock &fb) {
                    return fb.filament_id >= 0 && fb.filament_id == idle.last_filament_id && fb.upper_gcode_id == prev_upper_gcode_id;
                });
            if (prev != filament_usage_blocks.end())
                for (const ExtruderPreHeating::ExtruderUsageBlcok &nc : extruder_usage_blocks) {
                    if (nc.end_filament != prev->filament_id || nc.end_id >= machine_end_gcode_start_id ||
                        nc.start_id >= prev->upper_gcode_id || nc.end_id <= prev->lower_gcode_id)
                        continue;
                    if (nc.post_extrusion_start_id < nc.post_extrusion_end_id) {
                        idle.partial_free_lower_id = nc.post_extrusion_start_id;
                        idle.partial_free_upper_id = nc.post_extrusion_end_id;
                    }
                    if (nc.end_id < idle.free_upper_gcode_id)
                        idle.free_lower_gcode_id = nc.end_id;
                    break;
                }
            for (const ExtruderPreHeating::ExtruderUsageBlcok &nc : extruder_usage_blocks) {
                if (nc.start_filament != idle.next_filament_id || nc.start_id <= machine_start_gcode_end_id)
                    continue;
                if (nc.start_id < prev_upper_gcode_id || nc.start_id >= next_lower_gcode_id || nc.end_id < next_lower_gcode_id)
                    continue;
                idle.ignore_cooling_before_tower = nc.ignore_cooling_before_tower;
                break;
            }
        }
        sort(m_extruder_free_blocks.begin(), m_extruder_free_blocks.end(), [](const auto& a, const auto& b) {
            return a.free_lower_gcode_id < b.free_lower_gcode_id || (a.free_lower_gcode_id == b.free_lower_gcode_id && a.free_upper_gcode_id < b.free_upper_gcode_id);
        });
    }
}

// ConfigOptionVector::get_at() for the vectors copied out of the config.
template<class T> static T value_at_or_front(const std::vector<T>& v, int i, T fallback)
{
    if (v.empty())
        return fallback;
    return i >= 0 && i < (int) v.size() ? v[i] : v.front();
}

// The core injector. Measures the idle-window duration from move.time[valid_machine_id], bails if it is
// below the threshold, and emits pre-cool M104 at the window start and pre-heat M104 (relocated out of
// SKIPPABLE blocks) at the back-solved heating-start move.
void GCodeProcessor::PreCoolingInjector::inject_cooling_heating_command(TimeProcessor::InsertedLinesMap& inserted_operation_lines, const ExtruderFreeBlock& block, float curr_temp, float target_temp, bool pre_cooling, bool pre_heating)
{
    auto get_valid_extruder_id = [&](int last_nozzle_id) {
        auto nozzle_opt = nozzle_group_result.get_nozzle_from_id(last_nozzle_id);
        return nozzle_opt ? nozzle_opt->extruder_id : 0;
    };

    auto is_pre_cooling_valid = [&nozzle_temps = this->filament_nozzle_temps, &pre_cooling_temps = this->filament_pre_cooling_temps](int idx) -> bool {
        if (idx < 0 || idx >= (int) pre_cooling_temps.size() || idx >= (int) nozzle_temps.size())
            return false;
        return pre_cooling_temps[idx] > 0 && pre_cooling_temps[idx] < nozzle_temps[idx];
    };

    auto get_partial_free_cooling_thres = [&](int idx) -> float {
        if (idx < 0 || idx >= (int) filament_nozzle_temps.size() || idx >= (int) filament_pre_cooling_temps.size())
            return 30.f;
        float temp_in_tower = filament_nozzle_temps[idx];
        return temp_in_tower - (float) (filament_pre_cooling_temps[idx]);
    };

    auto gcode_move_comp = [](const GCodeProcessorResult::MoveVertex& a, unsigned int gcode_id) {
        return a.gcode_id < gcode_id;
    };

    auto find_skip_block_end = [&skippable_blocks = this->skippable_blocks](unsigned int gcode_id) -> unsigned int {
        auto it = std::upper_bound(
            skippable_blocks.begin(), skippable_blocks.end(), gcode_id,
            [](unsigned int id, const std::pair<unsigned int, unsigned int>& block) { return id < block.first; });
        if (it != skippable_blocks.begin()) {
            auto candidate = std::prev(it);
            if (gcode_id >= candidate->first && gcode_id <= candidate->second)
                return candidate->second;
        }
        return 0;
    };

    auto find_skip_block_start = [&skippable_blocks = this->skippable_blocks](unsigned int gcode_id) -> unsigned int {
        auto it = std::upper_bound(
            skippable_blocks.begin(), skippable_blocks.end(), gcode_id,
            [](unsigned int id, const std::pair<unsigned int, unsigned int>& block) { return id < block.first; });
        if (it != skippable_blocks.begin()) {
            auto candidate = std::prev(it);
            if (gcode_id >= candidate->first && gcode_id <= candidate->second)
                return candidate->first;
        }
        return 0;
    };

    // The rewrite inserts after the referenced line. Use the preceding line to stay
    // outside the macro that changes the firmware's current and next hotend bindings.
    auto before_skippable_block = [&](unsigned int gcode_id) {
        while (const unsigned int start = find_skip_block_start(gcode_id))
            gcode_id = start - 1;
        return gcode_id;
    };

    auto adjust_iter = [&](GCodeProcessorResult::Moves::const_iterator iter,
                           const GCodeProcessorResult::Moves::const_iterator& begin,
                           const GCodeProcessorResult::Moves::const_iterator& end,
                           bool forward) -> GCodeProcessorResult::Moves::const_iterator {
        if (forward) {
            while (iter != end) {
                unsigned current_id = iter->gcode_id;
                unsigned skip_block_end = find_skip_block_end(current_id);
                if (skip_block_end == 0)
                    break;
                iter = std::lower_bound(iter, end, skip_block_end + 1, gcode_move_comp);
            }
        } else {
            while (iter != begin) {
                unsigned current_id = iter->gcode_id;
                unsigned skip_block_start = find_skip_block_start(current_id);
                if (skip_block_start == 0)
                    break;
                auto new_iter = std::lower_bound(begin, iter, skip_block_start, gcode_move_comp);
                if (new_iter == begin)
                    break;
                iter = std::prev(new_iter);
            }
        }
        return iter;
    };

    if ((!pre_cooling && !pre_heating) || block.free_upper_gcode_id <= block.free_lower_gcode_id)
        return;

    const unsigned int cooling_gcode_id = handle_hotend_as_extruder
        ? before_skippable_block(block.free_lower_gcode_id) : block.free_lower_gcode_id;
    if (handle_hotend_as_extruder && pre_cooling && cooling_gcode_id < machine_start_gcode_end_id)
        return;

    auto move_iter_lower = std::lower_bound(moves.begin(), moves.end(), block.free_lower_gcode_id, gcode_move_comp);
    auto move_iter_upper = std::lower_bound(moves.begin(), moves.end(), block.free_upper_gcode_id, gcode_move_comp); // closed iter

    if (move_iter_lower == moves.end() || move_iter_upper == moves.begin())
        return;
    --move_iter_upper;
    float complete_free_time_gap = 0; // time of complete free
    if (move_iter_lower == moves.begin())
        complete_free_time_gap = move_iter_upper->time[valid_machine_id];
    else
        complete_free_time_gap = move_iter_upper->time[valid_machine_id] - std::prev(move_iter_lower)->time[valid_machine_id];

    // Rack spans come from filament selections and do not describe a separate ramming phase.
    const bool apply_cooling_when_partial_free = pre_cooling && !handle_hotend_as_extruder && is_pre_cooling_valid(block.last_filament_id);
    float partial_free_time_gap = 0; // time of partial free
    if (!handle_hotend_as_extruder) {
        auto partial_free_move_lower = std::lower_bound(moves.begin(), moves.end(), block.partial_free_lower_id, gcode_move_comp);
        auto partial_free_move_upper = std::lower_bound(moves.begin(), moves.end(), block.partial_free_upper_id, gcode_move_comp); // closed iter
        if (partial_free_move_lower == moves.end() || partial_free_move_upper == moves.begin())
            return;
        --partial_free_move_upper;
        if (partial_free_move_lower == moves.begin())
            partial_free_time_gap = partial_free_move_upper->time[valid_machine_id];
        else
            partial_free_time_gap = partial_free_move_upper->time[valid_machine_id] - std::prev(partial_free_move_lower)->time[valid_machine_id];
    }

    if (move_iter_lower >= move_iter_upper)
        return;

    if (apply_cooling_when_partial_free && partial_free_time_gap + complete_free_time_gap < inject_time_threshold)
        return;

    if (!apply_cooling_when_partial_free && complete_free_time_gap < inject_time_threshold)
        return;

    int extruder_id = get_valid_extruder_id(block.last_nozzle_id);
    float ext_heating_rate = value_at_or_front(heating_rate, extruder_id, 1.0);
    const float ext_cooling_rate = value_at_or_front(cooling_rate, extruder_id, 1.0);
    const float parked_cooling_rate = handle_hotend_as_extruder
        ? static_cast<float>(value_at_or_front(cooling_rate_on_rack, extruder_id, static_cast<double>(ext_cooling_rate)))
        : ext_cooling_rate;
    if (handle_hotend_as_extruder && (!(ext_heating_rate > 0) || !std::isfinite(ext_heating_rate)
                                     || !(parked_cooling_rate > 0) || !std::isfinite(parked_cooling_rate)))
        return;

    auto add_M104_lines = [&](int gcode_id, int target_extruder, int target_temp, int target_filament, bool skippable, int next_filament_idx, int next_nozzle_id, TimeProcessor::InsertLineType type, const std::string& comment = std::string()) {
        auto format_line_M104 = [&](int target_extruder, int target_temp, int target_filament, bool skippable, int next_filament_idx, int next_nozzle_id, const std::string& comment = std::string()) -> std::vector<std::string> {
            std::vector<std::string> buffer;
            if (skippable) {
                const bool support_dynamic_nozzle_map = this->nozzle_group_result.is_support_dynamic_nozzle_map();
                std::string m632_line = "M632 S" + std::to_string(next_filament_idx);
                if (support_dynamic_nozzle_map)
                    m632_line += " H" + std::to_string(next_nozzle_id);
                if (value_at_or_front(extruder_max_nozzle_count, target_extruder, 1) > 1)
                    m632_line += " N R";
                m632_line += " W\n";
                buffer.emplace_back(std::move(m632_line));
            }
            if (!handle_hotend_as_extruder || !skippable)
                buffer.emplace_back("M400\n");
            std::string M104_line = "M104";
            if (handle_hotend_as_extruder) {
                M104_line += (" I" + std::to_string(target_filament == -1 ? next_filament_idx : target_filament));
            } else if (target_extruder != -1) {
                M104_line += (" T" + std::to_string(target_extruder < (int) physical_extruder_map.size() ? physical_extruder_map[target_extruder] : target_extruder));
            }

            M104_line += " S" + std::to_string(target_temp);
            M104_line += " N0"; // N0 means the gcode is generated by slicer
            if (handle_hotend_as_extruder)
                M104_line += skippable ? " W" : " C";

            if (!comment.empty())
                M104_line += " ;" + comment;
            M104_line += '\n';

            buffer.emplace_back(M104_line);

            if (skippable)
                buffer.emplace_back("M633\n");

            return buffer;
        };

        std::vector<std::string> line_buf = format_line_M104(target_extruder, target_temp, target_filament, skippable, next_filament_idx, next_nozzle_id, comment);
        for (auto& line : line_buf)
            inserted_operation_lines[gcode_id].emplace_back(line, type);
    };

    float idle_temperature = handle_hotend_as_extruder ? 0.f : 25.f;
    // Rack printers, as Bambu Studio: the filament held by the parked hotend may set a floor ("min_temperature_when_ec").
    if (handle_hotend_as_extruder && block.last_filament_id >= 0 && size_t(block.last_filament_id) < min_temperature_when_ec.size() &&
        min_temperature_when_ec[block.last_filament_id] >= 0.)
        idle_temperature = std::max(idle_temperature, float(min_temperature_when_ec[block.last_filament_id]));

    if (apply_cooling_when_partial_free) {
        float max_cooling_temp = std::min(curr_temp, std::min(get_partial_free_cooling_thres(block.last_filament_id), partial_free_time_gap * ext_cooling_rate));
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": partial cooling for %1% %2%") % max_cooling_temp % curr_temp;
        curr_temp = std::max(idle_temperature, curr_temp - max_cooling_temp); // set the temperature after doing cooling when post-extruding
        add_M104_lines(block.partial_free_lower_id, extruder_id, curr_temp, block.last_filament_id, false, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreCooling, "Multi extruder pre cooling in post extrusion");
    }

    if (pre_cooling && !pre_heating) {
        // only perform cooling
        if (handle_hotend_as_extruder)
            target_temp = block.next_filament_id < 0 ? idle_temperature : curr_temp - std::floor(complete_free_time_gap * parked_cooling_rate);
        if (target_temp >= curr_temp)
            return;
        int clamped_target = std::max((int) idle_temperature, (int) target_temp);
        add_M104_lines(cooling_gcode_id, extruder_id, clamped_target, block.last_filament_id, false, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreCooling, "Multi extruder pre cooling");
        return;
    }
    if (!pre_cooling && pre_heating) {
        // only perform heating
        if (target_temp <= curr_temp)
            return;
        float heating_start_time = move_iter_upper->time[valid_machine_id] - (target_temp - curr_temp) / ext_heating_rate;
        auto heating_move_iter = std::upper_bound(move_iter_lower, move_iter_upper + 1, heating_start_time, [valid_machine_id = this->valid_machine_id](float time, const GCodeProcessorResult::MoveVertex& a) { return time < a.time[valid_machine_id]; });
        if (handle_hotend_as_extruder) {
            const auto anchor = heating_move_iter == move_iter_lower ? move_iter_lower : std::prev(heating_move_iter);
            const auto heating_gcode_id = before_skippable_block(anchor->gcode_id);
            if (heating_gcode_id >= block.free_lower_gcode_id)
                add_M104_lines(heating_gcode_id, extruder_id, target_temp, block.next_filament_id, true, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreHeating, "Multi extruder pre heating");
            return;
        }
        if (heating_move_iter == move_iter_lower) {
            add_M104_lines(block.free_lower_gcode_id, extruder_id, target_temp, block.next_filament_id, true, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreHeating, "Multi extruder pre heating");
        } else {
            --heating_move_iter;
            heating_move_iter = adjust_iter(heating_move_iter, move_iter_lower, move_iter_upper, false);
            add_M104_lines(heating_move_iter->gcode_id, extruder_id, target_temp, block.next_filament_id, true, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreHeating, "Multi extruder pre heating");
        }
        return;
    }
    // perform cooling first and then perform heating
    float mid_temp = std::max(idle_temperature, (curr_temp * ext_heating_rate + target_temp * parked_cooling_rate - complete_free_time_gap * parked_cooling_rate * ext_heating_rate) / (parked_cooling_rate + ext_heating_rate));
    float heating_temp = target_temp - mid_temp;
    float heating_start_time = move_iter_upper->time[valid_machine_id] - heating_temp / ext_heating_rate;
    auto heating_move_iter = std::upper_bound(move_iter_lower, move_iter_upper + 1, heating_start_time, [valid_machine_id = this->valid_machine_id](float time, const GCodeProcessorResult::MoveVertex& a) { return time < a.time[valid_machine_id]; });
    if (heating_move_iter == move_iter_lower)
        return;
    --heating_move_iter;
    unsigned int heating_gcode_id;
    if (handle_hotend_as_extruder) {
        heating_gcode_id = before_skippable_block(heating_move_iter->gcode_id);
        if (heating_gcode_id <= block.free_lower_gcode_id)
            return;
        const auto after_anchor = std::upper_bound(move_iter_lower, heating_move_iter + 1, heating_gcode_id,
            [](unsigned int id, const GCodeProcessorResult::MoveVertex& move) { return id < move.gcode_id; });
        if (after_anchor == move_iter_lower)
            return;
        heating_move_iter = std::prev(after_anchor);
    } else {
        heating_move_iter = adjust_iter(heating_move_iter, move_iter_lower, move_iter_upper, false);
        heating_gcode_id = heating_move_iter->gcode_id;
    }

    // get the insert pos of heat cmd and recalculate time gap and delta temp
    float real_cooling_time = heating_move_iter->time[valid_machine_id] - move_iter_lower->time[valid_machine_id];
    int real_delta_temp = std::min((int) (real_cooling_time * parked_cooling_rate), (int) curr_temp);
    if (real_delta_temp == 0)
        return;
    int cooling_temp = std::max((int) idle_temperature, (int) curr_temp - real_delta_temp);
    add_M104_lines(cooling_gcode_id, extruder_id, cooling_temp, block.last_filament_id, false, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreCooling, "Multi extruder pre cooling");
    add_M104_lines(heating_gcode_id, extruder_id, target_temp, block.next_filament_id, true, block.next_filament_id, block.next_nozzle_id, TimeProcessor::InsertLineType::PreHeating, "Multi extruder pre heating");
}

// Single-extruder / A2L path. Idle windows are the gaps between consecutive per-filament usages on the
// same extruder; ignore_cooling_before_tower is forced true (pre-cooling before the tower is handled by
// the wipe-tower template, not the injector).
void GCodeProcessor::PreCoolingInjector::build_by_filament_blocks(const std::vector<ExtruderPreHeating::FilamentUsageBlock>& filament_usage_blocks_)
{
    m_extruder_free_blocks.clear();

    // Filament selections represent independent hotends on a rack printer.
    std::map<int, std::vector<ExtruderPreHeating::FilamentUsageBlock>> usage_by_idle_chain;
    for (auto& block : filament_usage_blocks_) {
        const int idle_chain = handle_hotend_as_extruder ? block.filament_id : block.extruder_id;
        usage_by_idle_chain[idle_chain].emplace_back(block);
    }
    ExtruderPreHeating::FilamentUsageBlock start_filament_block(-1, -1, -1, 0, machine_start_gcode_end_id);
    ExtruderPreHeating::FilamentUsageBlock end_filament_block(-1, -1, -1, machine_end_gcode_start_id, std::numeric_limits<unsigned int>::max());

    for (auto& elem : usage_by_idle_chain) {
        auto& blocks = elem.second;
        blocks.insert(blocks.begin(), start_filament_block);
        blocks.emplace_back(end_filament_block);
    }

    for (auto& elem : usage_by_idle_chain) {
        size_t extruder_id = elem.first;
        const auto& filament_blocks = elem.second;

        for (auto iter = filament_blocks.begin(); iter < filament_blocks.end(); ++iter) {
            auto niter = std::next(iter);
            if (niter == filament_blocks.end())
                break;
            ExtruderFreeBlock block;
            block.free_lower_gcode_id = iter->upper_gcode_id;
            block.last_filament_id = iter->filament_id;
            block.last_nozzle_id = iter->nozzle_id;
            block.free_upper_gcode_id = niter->lower_gcode_id;
            block.next_filament_id = niter->filament_id;
            block.next_nozzle_id = niter->nozzle_id;
            if (block.last_nozzle_id == -1)
                block.last_nozzle_id = block.next_nozzle_id;
            block.extruder_id = extruder_id;
            block.partial_free_lower_id = block.free_lower_gcode_id;
            block.partial_free_upper_id = block.free_lower_gcode_id;
            m_extruder_free_blocks.emplace_back(block);
        }
    }
    // A rack hotend gets its flag from the nozzle changes of the prime tower, see build_extruder_free_blocks().
    for (auto& block : m_extruder_free_blocks)
        block.ignore_cooling_before_tower = true;
    sort(m_extruder_free_blocks.begin(), m_extruder_free_blocks.end(), [](const auto& a, const auto& b) {
        return a.free_lower_gcode_id < b.free_lower_gcode_id || (a.free_lower_gcode_id == b.free_lower_gcode_id && a.free_upper_gcode_id < b.free_upper_gcode_id);
    });
}

// Multi-extruder path. Idle windows are the gaps between consecutive per-extruder usages, with
// post-extrusion partial-free sub-ranges (the tower ramming region).
void GCodeProcessor::PreCoolingInjector::build_by_extruder_blocks(const std::vector<ExtruderPreHeating::ExtruderUsageBlcok>& extruder_usage_blocks_)
{
    m_extruder_free_blocks.clear();
    std::map<int, std::vector<ExtruderPreHeating::ExtruderUsageBlcok>> per_extruder_usage_blocks;
    for (auto& block : extruder_usage_blocks_)
        per_extruder_usage_blocks[block.extruder_id].emplace_back(block);

    for (auto& elem : per_extruder_usage_blocks) {
        size_t extruder_id = elem.first;
        auto& blocks = elem.second;
        ExtruderPreHeating::ExtruderUsageBlcok start_filament_block;
        start_filament_block.initialize_step_1(extruder_id, 0, -1, -1);
        start_filament_block.initialize_step_2(machine_start_gcode_end_id);
        start_filament_block.initialize_step_3(machine_start_gcode_end_id, -1, machine_start_gcode_end_id, -1);

        ExtruderPreHeating::ExtruderUsageBlcok end_filament_block;
        end_filament_block.initialize_step_1(extruder_id, machine_end_gcode_start_id, -1, -1);
        end_filament_block.initialize_step_2(std::numeric_limits<int>::max());
        end_filament_block.initialize_step_3(std::numeric_limits<int>::max(), -1, std::numeric_limits<int>::max(), -1);

        blocks.insert(blocks.begin(), start_filament_block);
        blocks.emplace_back(end_filament_block);
    }

    for (auto& elem : per_extruder_usage_blocks) {
        size_t extruder_id = elem.first;
        const auto& extruder_usage_blocks = elem.second;
        for (auto iter = extruder_usage_blocks.begin(); iter != extruder_usage_blocks.end(); ++iter) {
            auto niter = std::next(iter);
            if (niter == extruder_usage_blocks.end())
                break;
            ExtruderFreeBlock block;
            block.free_lower_gcode_id = iter->end_id;
            block.last_filament_id = iter->end_filament;
            block.last_nozzle_id = iter->end_nozzle_id;
            block.free_upper_gcode_id = niter->start_id;
            block.next_filament_id = niter->start_filament;
            block.next_nozzle_id = niter->start_nozzle_id;
            if (block.last_nozzle_id == -1)
                block.last_nozzle_id = block.next_nozzle_id;
            block.extruder_id = extruder_id;
            block.partial_free_lower_id = iter->post_extrusion_start_id;
            block.partial_free_upper_id = iter->post_extrusion_end_id;
            block.ignore_cooling_before_tower = niter->ignore_cooling_before_tower;
            m_extruder_free_blocks.emplace_back(block);
        }
    }

    sort(m_extruder_free_blocks.begin(), m_extruder_free_blocks.end(), [](const auto& a, const auto& b) {
        return a.free_lower_gcode_id < b.free_lower_gcode_id || (a.free_lower_gcode_id == b.free_lower_gcode_id && a.free_upper_gcode_id < b.free_upper_gcode_id);
    });
}

void GCodeProcessor::UsedFilaments::reset()
{
    color_change_cache = 0.0f;
    volumes_per_color_change = std::vector<double>();

    model_extrude_cache = 0.0f;
    model_volumes_per_filament.clear();

    flush_per_filament.clear();

    role_cache = 0.0f;
    filaments_per_role.clear();

    wipe_tower_cache = 0.0f;
    wipe_tower_volumes_per_filament.clear();

    support_volume_cache = 0.0f;
    support_volumes_per_filament.clear();

    total_volume_cache = 0.0f;
    total_volumes_per_filament.clear();

    filament_retracted_volume.clear();
    recent_toolchange = false;
}

double GCodeProcessor::UsedFilaments::apply_retraction_tracking(double extruded_volume, size_t filament_id, double parking_volume, double extra_loading_volume)
{
    if (filament_id >= filament_retracted_volume.size())
        filament_retracted_volume.resize(filament_id + 1, parking_volume);

    if (recent_toolchange) {
        extruded_volume -= extra_loading_volume;
        recent_toolchange = false;
    }

    filament_retracted_volume[filament_id] -= extruded_volume;

    if (filament_retracted_volume[filament_id] < 0.0) {
        const double net_extruded_volume = -filament_retracted_volume[filament_id];
        filament_retracted_volume[filament_id] = 0.0;
        return net_extruded_volume;
    }

    return 0.0;
}

void GCodeProcessor::UsedFilaments::increase_support_caches(double extruded_volume)
{
    support_volume_cache += extruded_volume;
    role_cache += extruded_volume;
    total_volume_cache += extruded_volume;
}

void GCodeProcessor::UsedFilaments::increase_model_caches(double extruded_volume)
{
    color_change_cache += extruded_volume;
    model_extrude_cache += extruded_volume;
    role_cache += extruded_volume;
    total_volume_cache += extruded_volume;
}

void GCodeProcessor::UsedFilaments::increase_wipe_tower_caches(double extruded_volume)
{
    wipe_tower_cache += extruded_volume;
    role_cache += extruded_volume;
    total_volume_cache += extruded_volume;
}

void GCodeProcessor::UsedFilaments::process_color_change_cache()
{
    if (color_change_cache != 0.0f) {
        volumes_per_color_change.push_back(color_change_cache);
        color_change_cache = 0.0f;
    }
}


void GCodeProcessor::UsedFilaments::process_total_volume_cache(GCodeProcessor* processor)
{
    size_t active_filament_id = processor->get_filament_id();
    if (total_volume_cache!= 0.0f) {
        if (total_volumes_per_filament.find(active_filament_id) != total_volumes_per_filament.end())
            total_volumes_per_filament[active_filament_id] += total_volume_cache;
        else
            total_volumes_per_filament[active_filament_id] = total_volume_cache;
        total_volume_cache = 0.0f;
    }
}

void GCodeProcessor::UsedFilaments::process_model_cache(GCodeProcessor* processor)
{
    size_t active_filament_id = processor->get_filament_id();
    if (model_extrude_cache != 0.0f) {
        if (model_volumes_per_filament.find(active_filament_id) != model_volumes_per_filament.end())
            model_volumes_per_filament[active_filament_id] += model_extrude_cache;
        else
            model_volumes_per_filament[active_filament_id] = model_extrude_cache;
        model_extrude_cache = 0.0f;
    }
}

void GCodeProcessor::UsedFilaments::process_wipe_tower_cache(GCodeProcessor* processor)
{
    size_t active_filament_id = processor->get_filament_id();
    if (wipe_tower_cache != 0.0f) {
        if (wipe_tower_volumes_per_filament.find(active_filament_id) != wipe_tower_volumes_per_filament.end())
            wipe_tower_volumes_per_filament[active_filament_id] += wipe_tower_cache;
        else
            wipe_tower_volumes_per_filament[active_filament_id] = wipe_tower_cache;
        wipe_tower_cache = 0.0f;
    }
}

void GCodeProcessor::UsedFilaments::process_support_cache(GCodeProcessor* processor)
{
    size_t active_filament_id = processor->get_filament_id();
    if (support_volume_cache != 0.0f){
        if (support_volumes_per_filament.find(active_filament_id) != support_volumes_per_filament.end())
            support_volumes_per_filament[active_filament_id] += support_volume_cache;
        else
            support_volumes_per_filament[active_filament_id] = support_volume_cache;
        support_volume_cache = 0.0f;
    }
}

void GCodeProcessor::UsedFilaments::update_flush_per_filament(size_t filament_id, float flush_volume)
{
    if (flush_volume != 0.f) {
        if (flush_per_filament.find(filament_id) != flush_per_filament.end())
            flush_per_filament[filament_id] += flush_volume;
        else
            flush_per_filament[filament_id] = flush_volume;

        if (total_volumes_per_filament.find(filament_id) != total_volumes_per_filament.end())
            total_volumes_per_filament[filament_id] += flush_volume;
        else
            total_volumes_per_filament[filament_id] = flush_volume;
    }
}

void GCodeProcessor::UsedFilaments::process_role_cache(GCodeProcessor* processor)
{
    if (role_cache != 0.0f) {
        std::pair<double, double> filament = { 0.0f, 0.0f };

        double s = PI * sqr(0.5 * processor->m_result.filament_diameters[processor->get_filament_id()]);
        filament.first = role_cache / s * 0.001;
        filament.second = role_cache * processor->m_result.filament_densities[processor->get_filament_id()] * 0.001;

        ExtrusionRole active_role = processor->m_extrusion_role;
        if (filaments_per_role.find(active_role) != filaments_per_role.end()) {
            filaments_per_role[active_role].first += filament.first;
            filaments_per_role[active_role].second += filament.second;
        }
        else
            filaments_per_role[active_role] = filament;
        role_cache = 0.0f;
    }
}

void GCodeProcessor::UsedFilaments::process_caches(GCodeProcessor* processor)
{
    process_color_change_cache();
    process_model_cache(processor);
    process_role_cache(processor);
    process_wipe_tower_cache(processor);
    process_support_cache(processor);
    process_total_volume_cache(processor);
}

std::vector<double> GCodeProcessorResult::layer_print_zs() const
{
    std::vector<double> zs;
    unsigned int        layer = std::numeric_limits<unsigned int>::max();
    // The preview does not load the first move.
    for (size_t i = 1; i < moves.size(); ++i) {
        if (moves[i].layer_id == layer)
            continue;
        layer = moves[i].layer_id;
        if (layer >= layer_zs.size() || std::isnan(layer_zs[layer]))
            return {};
        zs.emplace_back(layer_zs[layer]);
    }
    return zs;
}

void GCodeProcessor::store_layer_z(float z)
{
    // The layer_id of the moves that follow.
    const size_t layer = std::max<unsigned int>(1, m_layer_id) - 1;
    if (m_result.layer_zs.size() <= layer)
        m_result.layer_zs.resize(layer + 1, std::numeric_limits<float>::quiet_NaN());
    m_result.layer_zs[layer] = z;
}

void GCodeProcessorResult::reset() {
    //BBS: add mutex for protection of gcode result
    lock();

    // moves and lines_ends grow with the print: free them, as no reset result reuses the capacity.
    Moves().swap(moves);
    clear_and_shrink(overhang_line_profiles);
    plate_mass = {};
    first_layer_print_bbox.reset();
    object_masses.clear();
    body_masses.clear();
    support_masses.clear();
    has_overhang_metadata = false;
    clear_and_shrink(lines_ends);
    printable_area = Pointfs();
    //BBS: add bed exclude area
    bed_exclude_area = Pointfs();
    wrapping_exclude_area = Pointfs();
    //BBS: add toolpath_outside
    toolpath_outside = false;
    exclusion_volume_path_checked = false;
    exclusion_volume_path_conflict = false;
    exclusion_volume_travel_conflict = false;
    exclusion_volume_extrusion_conflict = false;
    exclusion_volume_other_motion_conflict = false;
    exclusion_volume_conflict_gcode_id = 0;
    exclusion_volume_conflict_move_id = 0;
    exclusion_volume_conflict_move_type = EMoveType::Noop;
    exclusion_volume_conflict_extruder_id = -1;
    exclusion_volume_conflict_region_id = 0;
    exclusion_volume_conflict_used_unknown_z = false;
    //BBS: add label_object_enabled
    label_object_enabled = false;
    long_retraction_when_cut = false;
    timelapse_warning_code = 0;
    printable_height = 0.0f;
    machine_frame_transform_active = false;
    belt_tilt_angle = 0.f;
    belt_z_origin   = 0.f;
    settings_ids.reset();
    filaments_count = 0;
    backtrace_enabled = false;
    extruder_colors = std::vector<std::string>();
    filament_diameters = std::vector<float>(MIN_EXTRUDERS_COUNT, DEFAULT_FILAMENT_DIAMETER);
    required_nozzle_HRC = std::vector<int>(MIN_EXTRUDERS_COUNT, DEFAULT_FILAMENT_HRC);
    filament_densities = std::vector<float>(MIN_EXTRUDERS_COUNT, DEFAULT_FILAMENT_DENSITY);
    filament_costs = std::vector<float>(MIN_EXTRUDERS_COUNT, DEFAULT_FILAMENT_COST);
    custom_gcode_per_print_z = std::vector<CustomGCode::Item>();
    spiral_vase_mode = false;
    layer_zs.clear();
    layer_filaments.clear();
    filament_change_sequence.clear();
    used_mixed_filaments.clear();
    nozzle_change_sequence.clear();
    optimal_assignment.clear();
    filament_change_count_map.clear();
    warnings.clear();
    // keep the grouping-result field default-empty across resets.
    nozzle_group_result.reset();
    // per-extruder hotend types (pre-heat injector input); repopulated by apply_config.
    extruder_types.clear();
    // machine-slot layout of the per-variant printer arrays; repopulated by apply_config.
    printer_extruder_variant.clear();
    printer_extruder_id.clear();
    // SKIPPABLE per-type accumulated time.
    skippable_part_time.clear();

    //BBS: add mutex for protection of gcode result
    unlock();
    //BBS: add logs
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(" %1%: this=%2% reset finished")%__LINE__%this;
}

const std::vector<std::pair<GCodeProcessor::EProducer, std::string>> GCodeProcessor::Producers = {
    //BBS: OrcaSlicer is also "bambu". Otherwise the time estimation didn't work.
    //FIXME: Workaround and should be handled when do removing-bambu
    { EProducer::OrcaSlicer, SLIC3R_APP_NAME },
    { EProducer::OrcaSlicer, "generated by OrcaSlicer" },
    { EProducer::OrcaSlicer, "generated by BambuStudio" },
    { EProducer::OrcaSlicer, "BambuStudio" }
    //{ EProducer::Slic3rPE,    "generated by Slic3r Bambu Edition" },
    //{ EProducer::Slic3r,      "generated by Slic3r" },
    //{ EProducer::SuperSlicer, "generated by SuperSlicer" },
    //{ EProducer::Cura,        "Cura_SteamEngine" },
    //{ EProducer::Simplify3D,  "G-Code generated by Simplify3D(R)" },
    //{ EProducer::CraftWare,   "CraftWare" },
    //{ EProducer::ideaMaker,   "ideaMaker" },
    //{ EProducer::KissSlicer,  "KISSlicer" }
};

unsigned int GCodeProcessor::s_result_id = 0;

// Results can be reset on several threads at once, as the layer cooling resets its own processor during an export.
static unsigned int next_result_id(unsigned int &last_id)
{
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    return ++ last_id;
}

bool GCodeProcessor::contains_reserved_tags(const std::string& gcode, unsigned int max_count, std::vector<std::string>& found_tag, bool is_bbl_printer)
{
    max_count = std::max(max_count, 1U);

    bool ret = false;

    CNumericLocalesSetter locales_setter;

    GCodeReader parser;
    auto& _tags = is_bbl_printer ? Reserved_Tags : Reserved_Tags_compatible;
    parser.parse_buffer(gcode, [&ret, &found_tag, max_count, _tags](GCodeReader& parser, const GCodeReader::GCodeLine& line) {
        std::string comment = line.raw();
        // Orca: an indented tag is processed as a tag too, see process_gcode_line()
        comment.erase(0, std::min(comment.find_first_not_of(" \t"), comment.size()));
        if (comment.length() > 2 && comment.front() == ';') {
            comment = comment.substr(1);
            for (const std::string& s : _tags) {
                if (boost::starts_with(comment, s)) {
                    ret = true;
                    found_tag.push_back(comment);
                    if (found_tag.size() == max_count) {
                        parser.quit_parsing();
                        return;
                    }
                }
            }
        }
        });

    return ret;
}

GCodeProcessor::GCodeProcessor()
: m_options_z_corrector(m_result)
{
    reset();
    m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].line_m73_main_mask = "M73 P%s R%s\n";
    m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].line_m73_stop_mask = "M73 C%s\n";
    m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].line_m73_main_mask = "M73 Q%s S%s\n";
    m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].line_m73_stop_mask = "M73 D%s\n";

    register_commands();
}

void GCodeProcessor::register_commands()
{
    // !!! registered command must be upper case
    std::unordered_map<std::string, CommandProcessor::command_handler_t> command_handler_list = {
        {"G0", [this](const GCodeReader::GCodeLine& line) { process_G0(line); }}, // Move
        {"G1", [this](const GCodeReader::GCodeLine& line) { process_G1(line); }}, // Move
        {"G2", [this](const GCodeReader::GCodeLine& line) { process_G2_G3(line, true); }}, // Move
        {"G3", [this](const GCodeReader::GCodeLine& line) { process_G2_G3(line, false); }}, // Move
        {"G4", [this](const GCodeReader::GCodeLine& line) { process_G4(line); }}, // Delay

        {"G10", [this](const GCodeReader::GCodeLine& line) { process_G10(line); }}, // Retract, or set tool temperature on RepRapFirmware
        {"G11", [this](const GCodeReader::GCodeLine& line) { process_G11(line); }}, // Unretract

        {"G20", [this](const GCodeReader::GCodeLine& line) { process_G20(line); }}, // Set Units to Inches
        {"G21", [this](const GCodeReader::GCodeLine& line) { process_G21(line); }}, // Set Units to Millimeters
        {"G22", [this](const GCodeReader::GCodeLine& line) { process_G22(line); }}, // Firmware controlled retract
        {"G23", [this](const GCodeReader::GCodeLine& line) { process_G23(line); }}, // Firmware controlled unretract
        {"G28", [this](const GCodeReader::GCodeLine& line) { process_G28(line); }}, // Move to origin
        {"G29", [this](const GCodeReader::GCodeLine& line) { process_G29(line); }},

        {"G90", [this](const GCodeReader::GCodeLine& line) { process_G90(line); }}, // Set to Absolute Positioning
        {"G91", [this](const GCodeReader::GCodeLine& line) { process_G91(line); }}, // Set to Relative Positioning
        {"G92", [this](const GCodeReader::GCodeLine& line) { process_G92(line); }}, // Set Position

        {"M1", [this](const GCodeReader::GCodeLine& line) { process_M1(line); }}, // Sleep or Conditional stop

        {"M82", [this](const GCodeReader::GCodeLine& line) { process_M82(line); }}, // Set extruder to absolute mode
        {"M83", [this](const GCodeReader::GCodeLine& line) { process_M83(line); }}, // Set extruder to relative mode

        {"M104", [this](const GCodeReader::GCodeLine& line) { process_M104(line); }}, // Set extruder temperature
        {"M106", [this](const GCodeReader::GCodeLine& line) { process_M106(line); }}, // Set fan speed
        {"M107", [this](const GCodeReader::GCodeLine& line) { process_M107(line); }}, // Disable fan
        {"M108", [this](const GCodeReader::GCodeLine& line) { process_M108(line); }}, // Set tool (Sailfish)
        {"M109", [this](const GCodeReader::GCodeLine& line) { process_M109(line); }}, // Set extruder temperature and wait

        {"M132", [this](const GCodeReader::GCodeLine& line) { process_M132(line); }}, // Recall stored home offsets
        {"M135", [this](const GCodeReader::GCodeLine& line) { process_M135(line); }}, // Set tool (MakerWare)

        {"M140", [this](const GCodeReader::GCodeLine& line) { process_M140(line); }}, // Set bed temperature
        {"M190", [this](const GCodeReader::GCodeLine& line) { process_M190(line); }}, // Wait bed temperature
        {"M191", [this](const GCodeReader::GCodeLine& line) { process_M191(line); }}, // Wait chamber temperature

        {"M201", [this](const GCodeReader::GCodeLine& line) { process_M201(line); }}, // Set max printing acceleration
        {"M203", [this](const GCodeReader::GCodeLine& line) { process_M203(line); }}, // Set maximum feedrate
        {"M204", [this](const GCodeReader::GCodeLine& line) { process_M204(line); }}, // Set default acceleration
        {"M205", [this](const GCodeReader::GCodeLine& line) { process_M205(line); }}, // Advanced settings
        {"M221", [this](const GCodeReader::GCodeLine& line) { process_M221(line); }}, // Set extrude factor override percentage

        {"M400", [this](const GCodeReader::GCodeLine& line) { process_M400(line); }}, // BBS delay
        {"M401", [this](const GCodeReader::GCodeLine& line) { process_M401(line); }}, // Repetier: Store x, y and z position
        {"M402", [this](const GCodeReader::GCodeLine& line) { process_M402(line); }}, // Repetier: Go to stored position
        {"M566", [this](const GCodeReader::GCodeLine& line) { process_M566(line); }}, // Set allowable instantaneous speed change
        {"M702", [this](const GCodeReader::GCodeLine& line) { process_M702(line); }}, // Unload the current filament into the MK3 MMU2 unit at the end of print.
        {"M1020", [this](const GCodeReader::GCodeLine& line) { process_M1020(line); }}, // Select Tool

// ORCA: Add Pressure Advance visualization support
        {"M900", [this](const GCodeReader::GCodeLine& line) { process_M900(line); }}, // Marlin: Set pressure advance
        {"M572", [this](const GCodeReader::GCodeLine& line) { process_M572(line); }}, // RepRapFirmware/Duet: Set pressure advance

        {"T", [this](const GCodeReader::GCodeLine& line) { process_T(line); }}, // Select Tool
        {"SYNC", [this](const GCodeReader::GCodeLine& line) { process_SYNC(line); }}, // SYNC TIME

        {"VG1", [this](const GCodeReader::GCodeLine& line) { process_VG1(line); }},
        {"VM104", [this](const GCodeReader::GCodeLine& line) { process_VM104(line); }},
        {"VM109", [this](const GCodeReader::GCodeLine& line) { process_VM109(line); }},
        {"M622", [this](const GCodeReader::GCodeLine& line) { process_M622(line);}},
        {"M623", [this](const GCodeReader::GCodeLine& line) { process_M623(line);}},
        {"M6211", [this](const GCodeReader::GCodeLine& line) { process_M6211(line); }}
    };

    std::unordered_set<std::string>early_quit_commands = {
        "T"
    };

    auto to_lowercase = [](std::string str)->std::string {
        std::transform(str.begin(), str.end(), str.begin(), [](unsigned char c) {
            return std::tolower(c);
            });
        return str;
        };

    for (auto elem : command_handler_list) {
        auto& uppercase_cmd = elem.first;
        auto& handler = elem.second;
        bool early_quit = early_quit_commands.count(uppercase_cmd) > 0;
        m_command_processor.register_command(uppercase_cmd, handler,early_quit);
        if (auto lowercase_cmd = to_lowercase(uppercase_cmd); lowercase_cmd != uppercase_cmd)
            m_command_processor.register_command(lowercase_cmd, handler,early_quit);
    }
}

void GCodeProcessor::process_M6211(const GCodeReader::GCodeLine& line)
{
    if (boost::algorithm::istarts_with(m_printer_model, "elegoo"))
        process_elegoo_M6211(line);
}

bool GCodeProcessor::check_multi_extruder_gcode_valid(const int                         extruder_size,
                                                      const Pointfs                     plate_printable_area,
                                                      const double                      plate_printable_height,
                                                      const Pointfs                     wrapping_exclude_area,
                                                      const std::vector<Polygons>      &unprintable_areas,
                                                      const std::vector<double>        &printable_heights,
                                                      const std::vector<int>           &filament_map,
                                                      const std::vector<std::set<int>> &unprintable_filament_types)
{
    m_result.limit_filament_maps.clear();
    m_result.gcode_check_result.reset();// including both single extruder machine printable area check result and multi extruder result
    Polygon plate_printable_poly = Polygon::new_scale(plate_printable_area);
    Polygon wrapping_exclude_poly = Polygon::new_scale(wrapping_exclude_area);

    m_result.limit_filament_maps.resize(filament_map.size(), 0);

    auto to_2d = [](const Vec3d &pos) -> Point {
        Point ps(scale_(pos.x()), scale_(pos.y()));
        return ps;
    };

    // Belt-printer post-gcode shear/scale/post_remap is applied as the final
    // step of BeltKinematics::to_machine, so MoveVertex.position is
    // in the printer's machine frame.  Undo it here so the XY area check
    // operates in the build-volume frame that printable_area is defined in
    // (the height checks below are skipped on belt printers).  For non-belt printers
    // (is_active() == false) apply_inverse is identity and behaviour is
    // unchanged from before.
    const bool machine_frame_active = m_machine_frame_transform.is_active();
    auto compare_pos = [&](const GCodeProcessorResult::MoveVertex &move) -> Vec3d {
        Vec3d pos = move.position.cast<double>();
        if (!machine_frame_active)
            return pos;
        Vec3d extruder_off = Vec3d::Zero();
        if (size_t(move.extruder_id) < m_extruder_offsets.size())
            extruder_off = m_extruder_offsets[move.extruder_id].cast<double>();
        // Strip plate + extruder offsets to recover the raw machine-frame
        // coordinate that was emitted into the G-code (see store_move_vertex).
        Vec3d machine(pos.x() - m_x_offset - extruder_off.x(),
                      pos.y() - m_y_offset - extruder_off.y(),
                      pos.z() - extruder_off.z() + m_z_offset);
        Vec3d build = m_machine_frame_transform.apply_inverse(machine);
        // Re-apply plate offset so the result matches plate_printable_poly,
        // which is translated by plate_offset below.
        return Vec3d(build.x() + m_x_offset, build.y() + m_y_offset, build.z());
    };

    struct GCodePosInfo
    {
        BoundingBox extents;
        float       max_print_z { 0.f };
    };
    using GCodePathPos = std::map<int, std::map<int, GCodePosInfo>>; // object_id, filament_id, pos
    const GCodePathPos gcode_path_pos = tbb::parallel_reduce(
        tbb::blocked_range<size_t>(0, m_result.moves.size(), 1 << 15), GCodePathPos(),
        [&](const tbb::blocked_range<size_t> &range, GCodePathPos path_pos) {
            // Consecutive moves nearly always share the object and the filament.
            GCodePosInfo *info        = nullptr;
            int           object_id   = 0;
            int           filament_id = 0;
            auto          it          = m_result.moves.cbegin() + range.begin();
            for (size_t i = range.begin(); i != range.end(); ++i, ++it) {
                const GCodeProcessorResult::MoveVertex &move = *it;
                // sometimes, the start line extrude was outside the edge of plate a little, this is allowed, so custom G-code is not checked
                if (move.type != EMoveType::Extrude || move.extrusion_role == ExtrusionRole::erCustom)
                    continue;
                if (info == nullptr || object_id != move.object_label_id || filament_id != int(move.extruder_id)) {
                    object_id   = move.object_label_id;
                    filament_id = int(move.extruder_id);
                    info        = &path_pos[object_id][filament_id];
                }
                const Vec3d cp = compare_pos(move);
                // For belt printers we read Z from the inverse-transformed position
                // (post-origin-snap, pre-machine-frame).  Otherwise keep the
                // original print_z source (the slicer's layer-Z comment) so
                // non-belt behaviour is bit-for-bit unchanged.
                const float z_for_height = machine_frame_active ? float(cp.z()) : move.print_z;
                info->extents.merge(to_2d(cp));
                info->max_print_z = std::max(info->max_print_z, z_for_height);
            }
            return path_pos;
        },
        [](GCodePathPos left, const GCodePathPos &right) {
            for (const auto &[object_id, filaments] : right)
                for (const auto &[filament_id, info] : filaments) {
                    GCodePosInfo &merged = left[object_id][filament_id];
                    merged.extents.merge(info.extents);
                    merged.max_print_z = std::max(merged.max_print_z, info.max_print_z);
                }
            return left;
        });

    bool valid = true;
    Point plate_offset = Point(scale_(m_x_offset), scale_(m_y_offset));
    plate_printable_poly.translate(plate_offset);
    //wrapping_exclude_poly.translate(plate_offset);
    BoundingBox plate_printable_bbox = plate_printable_poly.bounding_box();
    if (plate_printable_poly.is_valid()) {
        plate_printable_bbox.offset(scale_(2.0)); // Expand the range to provide a tolerance
        BuildVolume::open_edge(plate_printable_bbox, m_belt_open_edge);
    } else
        plate_printable_bbox.defined = false; //when this is used, the printable area config was missing, something wrong

    std::vector<BoundingBox> unprintable_bboxes;
    for (const Polygons &polys : unprintable_areas)
        unprintable_bboxes.emplace_back(get_extents(polys));
    // Bit i is set when the path's box reaches extruder i's unprintable region. An area inset on two
    // adjacent sides or more leaves an L-, U- or frame-shaped region with a bed-sized bounding box, so
    // the region's box only pre-filters. The path's box is grown so edge contact still counts and a
    // straight path still has an area, then moved off the plate into the regions' bed coordinates.
    auto unprintable_extruders = [&unprintable_areas, &unprintable_bboxes, &plate_offset](const BoundingBox &path_bbox) {
        BoundingBox bbox = path_bbox.inflated(SCALED_EPSILON);
        bbox.translate(-plate_offset);
        uint64_t mask = 0;
        for (size_t i = 0; i < unprintable_areas.size(); ++i)
            if (!unprintable_areas[i].empty() && unprintable_bboxes[i].overlap(bbox) &&
                !intersection(unprintable_areas[i], bbox.polygon()).empty())
                mask |= uint64_t(1) << i;
        return mask;
    };

    for (auto obj_iter = gcode_path_pos.begin(); obj_iter != gcode_path_pos.end(); ++obj_iter) {
        int                                object_label_id = obj_iter->first;
        const std::map<int, GCodePosInfo> &path_pos        = obj_iter->second;
        for (auto iter = path_pos.begin(); iter != path_pos.end(); ++iter) {
            int extruder_id = filament_map[iter->first] - 1;
            // A filament map entry of 0 names no extruder, and the errors below are listed under the
            // filament's extruder, so leave that filament unchecked.
            if (extruder_id < 0)
                continue;
            // Like the box of a polygon, the box of a straight path is left undefined.
            const BoundingBox bbox(iter->second.extents.min, iter->second.extents.max);
            if (plate_printable_bbox.defined) {
                if (!plate_printable_bbox.contains(bbox)) { // out of the bed area
                    m_result.gcode_check_result.error_code |= (1<<2);
                    std::pair<int, int> filament_to_object_id;
                    filament_to_object_id.first  = iter->first;
                    filament_to_object_id.second = object_label_id;
                    m_result.gcode_check_result.print_area_error_infos[extruder_id].push_back(filament_to_object_id);
                    valid = false;
                }
            }
            // Belt printers: the Z recorded here grows with belt travel (machine Z with the
            // frame transform, the slicing-frame Z without it), while printable_height is the
            // clearance above the belt; the two are not comparable, so the over-height check
            // is skipped, as the preview's ToolHeightOutside warning already is.
            // Print::validate() checks the object's height against the clearance.
            if ( !m_belt_printer && iter->second.max_print_z > plate_printable_height ) { //over height
                m_result.gcode_check_result.error_code |= (1 << 3);
                std::pair<int, int> filament_to_object_id;
                filament_to_object_id.first  = iter->first;
                filament_to_object_id.second = object_label_id;
                m_result.gcode_check_result.print_height_error_infos[extruder_id].push_back(filament_to_object_id);
                valid = false;
            }
            // if (wrapping_exclude_poly.is_valid()) {
            //     if (wrapping_exclude_poly.bounding_box().overlap(bbox)) { // get into the wrapping area
            //         m_result.gcode_check_result.error_code |= (1 << 4);
            //         std::pair<int, int> filament_to_object_id;
            //         filament_to_object_id.first  = iter->first;
            //         filament_to_object_id.second = object_label_id;
            //         m_result.gcode_check_result.print_area_error_infos[extruder_id].push_back(filament_to_object_id);
            //         valid = false;
            //     }
            // }

            if (extruder_size > 1) {// in multi extruder condition
                const uint64_t unprintable_mask = unprintable_extruders(bbox);
                // check printable area
                if ((extruder_id < unprintable_areas.size()) && (unprintable_mask & (uint64_t(1) << extruder_id))) {
                    m_result.gcode_check_result.error_code |= 1;
                    std::pair<int, int>         filament_to_object_id;
                    filament_to_object_id.first = iter->first;
                    filament_to_object_id.second = object_label_id;
                    m_result.gcode_check_result.print_area_error_infos[extruder_id].push_back(filament_to_object_id);
                    valid = false;
                }

                // check printable height
                if (!m_belt_printer && (extruder_id < printable_heights.size()) && (iter->second.max_print_z > printable_heights[extruder_id])) {
                    m_result.gcode_check_result.error_code |= (1 << 1);
                    std::pair<int, int> filament_to_object_id;
                    filament_to_object_id.first  = iter->first;
                    filament_to_object_id.second = object_label_id;
                    m_result.gcode_check_result.print_height_error_infos[extruder_id].push_back(filament_to_object_id);
                    m_result.limit_filament_maps[iter->first] |= uint64_t(1) << extruder_id;
                    valid = false;
                }

                m_result.limit_filament_maps[iter->first] |= unprintable_mask;
            }
        }
    }

    // apply unprintable filament type result
    for (int extruder_id = 0; extruder_id < unprintable_filament_types.size(); ++extruder_id) {
        const std::set<int> &filament_ids = unprintable_filament_types[extruder_id];
        for (int filament_id : filament_ids) {
            m_result.limit_filament_maps[filament_id] |= uint64_t(1) << extruder_id;
        }
    };

    return valid;
}

void GCodeProcessor::apply_config(const PrintConfig& config)
{
    m_parser.apply_config(config);

    m_flavor = config.gcode_flavor;
    m_printer_model = config.printer_model.value;

    m_single_extruder_multi_material = config.single_extruder_multi_material;

    size_t filament_count = config.filament_diameter.values.size();
    m_result.filaments_count = filament_count;

    // On SEMM printers using Type 2 wipe tower with filament ramming (e.g. Prusa MMU),
    // filaments are parked in the cooling tube and oscillate during cooling/stamping/loading.
    // Track per-filament retracted volume so those non-extruding moves are not billed as plastic.
    const bool is_wipe_tower_type2 = !m_machine.is_bambu() && config.wipe_tower_type.value == WipeTowerType::Type2;
    m_track_retracted_filament = config.single_extruder_multi_material && filament_count > 1
                                 && config.enable_prime_tower && is_wipe_tower_type2
                                 && config.enable_filament_ramming;
    if (m_track_retracted_filament) {
        m_parking_position   = static_cast<float>(config.parking_pos_retraction.value);
        m_extra_loading_move = static_cast<float>(config.extra_loading_move.value);
    }

    // Orca:
    m_is_XL_printer = is_XL_printer(config);
    m_preheat_time = config.preheat_time;
    m_preheat_steps = config.preheat_steps;
    // sanity check
    if(m_preheat_steps < 1)
        m_preheat_steps = 1;
    m_result.backtrace_enabled = config.ooze_prevention && m_preheat_time > 0 && (m_is_XL_printer || (!m_single_extruder_multi_material && filament_count > 1));

    assert(config.nozzle_volume.size() == config.nozzle_diameter.size());
    m_nozzle_volume.resize(config.nozzle_volume.size());
    for (size_t idx = 0; idx < config.nozzle_volume.size(); ++idx)
        m_nozzle_volume[idx] = config.nozzle_volume.values[idx];

    m_physical_extruder_map = config.physical_extruder_map.values;
    m_is_imex = config.is_imex.value;
    // Multi-nozzle context state, consumed by the multi-nozzle time model and pre-heat injector.
    m_extruder_max_nozzle_count = config.extruder_max_nozzle_count.values;

    // Pre-heat / pre-cool injector estimator inputs. Gated on enable_pre_heating; the injector
    // side-pass that consumes them runs later in run_second_pass_injection. has_filament_switcher is
    // read defensively because it is registered as a ConfigDef only, not a static PrintConfig member.
    m_filament_types.resize(filament_count);
    for (size_t idx = 0; idx < filament_count; ++idx)
        m_filament_types[idx] = config.filament_type.get_at(idx);
    m_nozzle_diameter                    = config.nozzle_diameter.values;
    m_hotend_cooling_rate                = config.hotend_cooling_rate.values;
    m_hotend_cooling_rate_on_rack        = config.hotend_cooling_rate_on_rack.values;
    m_hotend_heating_rate                = config.hotend_heating_rate.values;
    m_filament_pre_cooling_temp          = config.filament_pre_cooling_temperature.values;
    m_filament_preheat_temperature_delta = config.filament_preheat_temperature_delta.values;
    m_min_temperature_when_ec            = config.min_temperature_when_ec.values;
    m_enable_pre_heating                 = config.enable_pre_heating.value;
    m_handle_hotend_as_extruder          = config.handle_hotend_as_extruder.value;
    if (const ConfigOptionBool* has_switcher = config.option<ConfigOptionBool>("has_filament_switcher"))
        m_has_filament_switcher = has_switcher->value;
    m_result.extruder_types.resize(config.extruder_type.values.size());
    for (size_t idx = 0; idx < config.extruder_type.values.size(); ++idx)
        m_result.extruder_types[idx] = static_cast<ExtruderType>(config.extruder_type.values[idx]);
    m_result.printer_extruder_variant = config.printer_extruder_variant.values;
    m_result.printer_extruder_id      = config.printer_extruder_id.values;

    m_extruder_offsets.resize(filament_count);
    m_extruder_colors.resize(filament_count);
    m_result.filament_diameters.resize(filament_count);
    m_result.required_nozzle_HRC.resize(filament_count);
    m_result.filament_densities.resize(filament_count);
    m_result.filament_vitrification_temperature.resize(filament_count);
    m_result.filament_costs.resize(filament_count);
    m_extruder_temps.resize(filament_count);
    m_filament_nozzle_temp.resize(filament_count);
    m_filament_nozzle_temp_first_layer.resize(filament_count);
    m_result.nozzle_hrc = static_cast<int>(config.nozzle_hrc.getInt());
    std::vector<NozzleType>(config.nozzle_type.size()).swap(m_result.nozzle_type);
    for (size_t idx = 0; idx < m_result.nozzle_type.size(); ++idx) {
        m_result.nozzle_type[idx] = NozzleType(config.nozzle_type.values[idx]);
    }

    std::vector<int> filament_map = config.filament_map.values; // 1 based idxs
    // if filament map has wrong length, set filament to master extruder_id
    filament_map.resize(filament_count, config.master_extruder_id.value);

    for (size_t i = 0; i < filament_count; ++ i) {
        m_extruder_offsets[i] = to_3d(config.extruder_offset.get_at(filament_map[i] - 1).cast<float>().eval(), 0.f);
        m_extruder_colors[i]            = static_cast<unsigned char>(i);
        // Orca: pre-heat bookkeeping reads the filament's first per-variant column by design;
        // it feeds estimation-side heat-up modelling only, never the emitted commands.
        m_filament_nozzle_temp_first_layer[i] = static_cast<int>(config.nozzle_temperature_initial_layer.get_at(i));
        m_filament_nozzle_temp[i]      = static_cast<int>(config.nozzle_temperature.get_at(i));
        if (m_filament_nozzle_temp[i] == 0) {
            // This means the value should be ignored and first layer temp should be used.
            m_filament_nozzle_temp[i] = m_filament_nozzle_temp_first_layer[i];
        }
        m_result.filament_diameters[i]  = static_cast<float>(config.filament_diameter.get_at(i));
        m_result.required_nozzle_HRC[i] = static_cast<int>(config.required_nozzle_HRC.get_at(i));
        m_result.filament_densities[i]  = static_cast<float>(config.filament_density.get_at(i));
        m_result.filament_vitrification_temperature[i] = static_cast<float>(config.temperature_vitrification.get_at(i));
        m_result.filament_costs[i]      = static_cast<float>(config.filament_cost.get_at(i));
    }

    if (m_flavor == gcfMarlinLegacy || m_flavor == gcfMarlinFirmware || m_flavor == gcfKlipper || m_flavor == gcfRepRapFirmware) {
        m_time_processor.machine_limits = reinterpret_cast<const MachineEnvelopeConfig&>(config);
        if (m_flavor == gcfMarlinLegacy || m_flavor == gcfKlipper) {
            // Legacy Marlin does not have separate travel acceleration, it uses the 'extruding' value instead.
            m_time_processor.machine_limits.machine_max_acceleration_travel = m_time_processor.machine_limits.machine_max_acceleration_extruding;
        }
        if (m_flavor == gcfRepRapFirmware) {
            // RRF does not support setting min feedrates. Set them to zero.
            m_time_processor.machine_limits.machine_min_travel_rate.values.assign(m_time_processor.machine_limits.machine_min_travel_rate.size(), 0.);
            m_time_processor.machine_limits.machine_min_extruding_rate.values.assign(m_time_processor.machine_limits.machine_min_extruding_rate.size(), 0.);
        }
    }

    // Filament load / unload times are not specific to a firmware flavor. Let anybody use it if they find it useful.
    // As of now the fields are shown at the UI dialog in the same combo box as the ramming values, so they
    // are considered to be active for the single extruder multi-material printers only.
    m_time_processor.filament_load_times = static_cast<float>(config.machine_load_filament_time.value);
    m_time_processor.filament_unload_times = static_cast<float>(config.machine_unload_filament_time.value);
    m_time_processor.machine_tool_change_time = static_cast<float>(config.machine_tool_change_time.value);

    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        float max_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_extruding, i);
        m_time_processor.machines[i].max_acceleration = max_acceleration;
        m_time_processor.machines[i].acceleration     = (max_acceleration > 0.0f) ? max_acceleration : DEFAULT_ACCELERATION;
        float max_retract_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_retracting, i);
        m_time_processor.machines[i].max_retract_acceleration = max_retract_acceleration;
        m_time_processor.machines[i].retract_acceleration     = (max_retract_acceleration > 0.0f) ? max_retract_acceleration :
                                                                                                    DEFAULT_RETRACT_ACCELERATION;
        float max_travel_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_travel, i);
        if (!GCodeWriter::supports_separate_travel_acceleration(config.gcode_flavor.value)){
            max_travel_acceleration = 0;
        }
        m_time_processor.machines[i].max_travel_acceleration = max_travel_acceleration;
        m_time_processor.machines[i].travel_acceleration     = (max_travel_acceleration > 0.0f) ? max_travel_acceleration :
                                                                                                  DEFAULT_TRAVEL_ACCELERATION;
    }

    m_disable_m73 = config.disable_m73;

    const ConfigOptionFloat* initial_layer_print_height = config.option<ConfigOptionFloat>("initial_layer_print_height");
    if (initial_layer_print_height != nullptr)
        m_first_layer_height = std::abs(initial_layer_print_height->value);

    m_result.printable_height = config.printable_height;

    // Belt printer: cache the post-gcode machine-frame transform so the
    // multi-extruder validator can undo it and compare against build-volume
    // bounds rather than machine-frame positions.
    m_machine_frame_transform.init_from_config(config);
    m_result.machine_frame_transform_active = m_machine_frame_transform.is_active();
    m_belt_printer = config.belt_printer.value;
    // The bed-area check compares G-code X and Y, so the open edge follows the axis remap. A belt axis
    // remapped to G-code Z is never checked there and needs no opening.
    m_belt_open_edge.reset();
    if (const std::optional<BedOpenEdge> edge = BeltTransformPipeline::infinite_axis_edge(config))
        for (const int gcode_axis : { 0, 1 }) {
            const int remap = static_cast<int>((gcode_axis == 0 ? config.gcode_remap_x : config.gcode_remap_y).value);
            // Values 0-2 are pos_x/y/z; neg_* and rev_* (3-8) flip the sign of the source axis remap % 3.
            if (remap % 3 == edge->axis)
                m_belt_open_edge = BedOpenEdge{ gcode_axis, edge->at_max != (remap >= 3) };
        }
    m_belt_linear  = m_belt_printer ? std::optional<Matrix3d>(BeltTransformPipeline::build_gcode_back_transform(config).linear()) :
                                      std::nullopt;

    auto filament_maps = config.option<ConfigOptionInts>("filament_map");
    if (filament_maps != nullptr) {
        m_filament_maps = filament_maps->values;
        std::transform(m_filament_maps.begin(), m_filament_maps.end(), m_filament_maps.begin(), [](int value) {return value - 1; });
    }

    const ConfigOptionBool* spiral_vase = config.option<ConfigOptionBool>("spiral_mode");
    if (spiral_vase != nullptr) {
        m_detect_layer_based_on_tag = spiral_vase->value;
        m_result.spiral_vase_mode = spiral_vase->value;
    }

    const ConfigOptionBool* has_scarf_joint_seam = config.option<ConfigOptionBool>("has_scarf_joint_seam");
    if (has_scarf_joint_seam != nullptr)
        m_detect_layer_based_on_tag = m_detect_layer_based_on_tag || has_scarf_joint_seam->value;

    const ConfigOptionBool* manual_filament_change = config.option<ConfigOptionBool>("manual_filament_change");
    if (manual_filament_change != nullptr)
        m_manual_filament_change = manual_filament_change->value;

    const ConfigOptionFloat* z_offset = config.option<ConfigOptionFloat>("z_offset");
    if (z_offset != nullptr)
        m_z_offset = z_offset->value;

}

void GCodeProcessor::apply_config(const DynamicPrintConfig& config)
{
    m_parser.apply_config(config);

    // Belt printer: remember the file's belt keys for export_config_for_render(). The
    // config block lists belt_printer for every printer, so a non-belt file loaded while
    // a belt printer is selected switches the preview's belt view off, and a belt file
    // loaded on another printer brings its own tilt, remaps and bed along.
    m_belt_render_config.clear();
    m_belt_linear.reset();
    {
        const auto *belt = config.option<ConfigOptionBool>("belt_printer");
        if (belt != nullptr) {
            static const char *belt_keys[] = {
                "belt_printer", "belt_slice_rotation", "belt_slice_rotation_angle",
                "gcode_remap_x", "gcode_remap_y", "gcode_remap_z",
                "belt_frame_tilt_decouple", "belt_frame_tilt_angle",
            };
            for (const char *key : belt_keys)
                if (const ConfigOption *opt = config.option(key); opt != nullptr)
                    m_belt_render_config.set_key_value(key, opt->clone());
            // The Rev remaps mirror inside the build volume, so the designed view needs
            // the bed the file was sliced for. Only a belt file may override it.
            static const char *bed_keys[] = { "printable_area", "printable_height" };
            if (belt->value) {
                for (const char *key : bed_keys)
                    if (const ConfigOption *opt = config.option(key); opt != nullptr)
                        m_belt_render_config.set_key_value(key, opt->clone());
                // The preview maps the file by these keys as well.
                FullPrintConfig belt_config;
                belt_config.apply(m_belt_render_config, true);
                m_belt_linear = BeltTransformPipeline::build_gcode_back_transform(belt_config).linear();
            }
        }
    }

    //BBS
    const ConfigOptionFloatsNullable* nozzle_volume = config.option<ConfigOptionFloatsNullable>("nozzle_volume");
    if (nozzle_volume != nullptr) {
        m_nozzle_volume.resize(nozzle_volume->size(), 0);
        for (size_t idx = 0; idx < nozzle_volume->size(); ++idx)
            m_nozzle_volume[idx] = nozzle_volume->values[idx];
    }

    const ConfigOptionInt *nozzle_HRC = config.option<ConfigOptionInt>("nozzle_hrc");
    if (nozzle_HRC != nullptr) m_result.nozzle_hrc = nozzle_HRC->value;

    const ConfigOptionInts* physical_extruder_map = config.option<ConfigOptionInts>("physical_extruder_map");
    if (physical_extruder_map != nullptr) {
        m_physical_extruder_map = physical_extruder_map->values;
    }
    if (const ConfigOptionBool* is_imex = config.option<ConfigOptionBool>("is_imex"); is_imex != nullptr)
        m_is_imex = is_imex->value;

    // Multi-nozzle context state, consumed by the multi-nozzle time model and pre-heat injector.
    const ConfigOptionIntsNullable* extruder_max_nozzle_count = config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    if (extruder_max_nozzle_count != nullptr) {
        m_extruder_max_nozzle_count = extruder_max_nozzle_count->values;
    }

    // Pre-heat / pre-cool injector estimator inputs. Gated on enable_pre_heating; consumed later by the
    // injector side-pass. nozzle_diameter uses the non-nullable ConfigOptionFloats type.
    const ConfigOptionFloatsNullable* hotend_cooling_rate = config.option<ConfigOptionFloatsNullable>("hotend_cooling_rate");
    if (hotend_cooling_rate != nullptr)
        m_hotend_cooling_rate = hotend_cooling_rate->values;
    if (const auto* rate = config.option<ConfigOptionFloatsNullable>("hotend_cooling_rate_on_rack"))
        m_hotend_cooling_rate_on_rack = rate->values;

    const ConfigOptionFloatsNullable* hotend_heating_rate = config.option<ConfigOptionFloatsNullable>("hotend_heating_rate");
    if (hotend_heating_rate != nullptr)
        m_hotend_heating_rate = hotend_heating_rate->values;

    const ConfigOptionIntsNullable* filament_pre_cooling_temperature = config.option<ConfigOptionIntsNullable>("filament_pre_cooling_temperature");
    if (filament_pre_cooling_temperature != nullptr)
        m_filament_pre_cooling_temp = filament_pre_cooling_temperature->values;

    const ConfigOptionFloatsNullable* filament_preheat_temperature_delta = config.option<ConfigOptionFloatsNullable>("filament_preheat_temperature_delta");
    if (filament_preheat_temperature_delta != nullptr)
        m_filament_preheat_temperature_delta = filament_preheat_temperature_delta->values;
    if (const ConfigOptionFloats *min_temperature_when_ec = config.option<ConfigOptionFloats>("min_temperature_when_ec"))
        m_min_temperature_when_ec = min_temperature_when_ec->values;

    const ConfigOptionBool* enable_pre_heating = config.option<ConfigOptionBool>("enable_pre_heating");
    if (enable_pre_heating != nullptr)
        m_enable_pre_heating = enable_pre_heating->value;

    const ConfigOptionBool* handle_hotend_as_extruder = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    if (handle_hotend_as_extruder != nullptr)
        m_handle_hotend_as_extruder = handle_hotend_as_extruder->value;

    const ConfigOptionBool* has_filament_switcher = config.option<ConfigOptionBool>("has_filament_switcher");
    if (has_filament_switcher != nullptr)
        m_has_filament_switcher = has_filament_switcher->value;

    const ConfigOptionFloats* nozzle_diameter = config.option<ConfigOptionFloats>("nozzle_diameter");
    if (nozzle_diameter != nullptr)
        m_nozzle_diameter = nozzle_diameter->values;

    const ConfigOptionStrings* filament_type = config.option<ConfigOptionStrings>("filament_type");
    if (filament_type != nullptr) {
        m_filament_types.resize(filament_type->size());
        for (size_t idx = 0; idx < filament_type->size(); ++idx)
            m_filament_types[idx] = filament_type->get_at(idx);
    }

    const ConfigOptionEnumsGeneric* extruder_type = config.option<ConfigOptionEnumsGeneric>("extruder_type");
    if (extruder_type != nullptr) {
        m_result.extruder_types.resize(extruder_type->values.size());
        for (size_t idx = 0; idx < extruder_type->values.size(); ++idx)
            m_result.extruder_types[idx] = static_cast<ExtruderType>(extruder_type->values[idx]);
    }

    if (const ConfigOptionStrings* pe_variant = config.option<ConfigOptionStrings>("printer_extruder_variant"))
        m_result.printer_extruder_variant = pe_variant->values;
    if (const ConfigOptionInts* pe_id = config.option<ConfigOptionInts>("printer_extruder_id"))
        m_result.printer_extruder_id = pe_id->values;

    const ConfigOptionEnumsGenericNullable* nozzle_type = config.option<ConfigOptionEnumsGenericNullable>("nozzle_type");
    if (nozzle_type != nullptr) {
        m_result.nozzle_type.resize(nozzle_type->size());
        for (size_t idx = 0; idx < nozzle_type->values.size(); ++idx) {
            m_result.nozzle_type[idx] = NozzleType(nozzle_type->values[idx]);
        }
    }

    const ConfigOptionEnum<GCodeFlavor>* gcode_flavor = config.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    if (gcode_flavor != nullptr)
        m_flavor = gcode_flavor->value;

    const ConfigOptionPoints* printable_area = config.option<ConfigOptionPoints>("printable_area");
    if (printable_area != nullptr)
        m_result.printable_area = make_counter_clockwise(printable_area->values);

    //BBS: add bed_exclude_area
    const ConfigOptionPoints* bed_exclude_area = config.option<ConfigOptionPoints>("bed_exclude_area");
    if (bed_exclude_area != nullptr)
        m_result.bed_exclude_area = bed_exclude_area->values;

    const ConfigOptionPoints* wrapping_exclude_area = config.option<ConfigOptionPoints>("wrapping_exclude_area");
    if (wrapping_exclude_area != nullptr)
        m_result.wrapping_exclude_area = wrapping_exclude_area->values;

    const ConfigOptionString* print_settings_id = config.option<ConfigOptionString>("print_settings_id");
    if (print_settings_id != nullptr)
        m_result.settings_ids.print = print_settings_id->value;

    const ConfigOptionStrings* filament_settings_id = config.option<ConfigOptionStrings>("filament_settings_id");
    if (filament_settings_id != nullptr)
        m_result.settings_ids.filament = filament_settings_id->values;

    const ConfigOptionString* printer_settings_id = config.option<ConfigOptionString>("printer_settings_id");
    if (printer_settings_id != nullptr)
        m_result.settings_ids.printer = printer_settings_id->value;

    const ConfigOptionString* printer_model = config.option<ConfigOptionString>("printer_model");
    if (printer_model != nullptr)
        m_printer_model = printer_model->value;

    // BBS
    m_result.filaments_count = config.option<ConfigOptionFloats>("filament_diameter")->values.size();

    const ConfigOptionFloats* filament_diameters = config.option<ConfigOptionFloats>("filament_diameter");
    if (filament_diameters != nullptr) {
        m_result.filament_diameters.clear();
        m_result.filament_diameters.resize(filament_diameters->values.size());
        for (size_t i = 0; i < filament_diameters->values.size(); ++i) {
            m_result.filament_diameters[i] = static_cast<float>(filament_diameters->values[i]);
        }
    }

    if (m_result.filament_diameters.size() < m_result.filaments_count) {
        for (size_t i = m_result.filament_diameters.size(); i < m_result.filaments_count; ++i) {
            m_result.filament_diameters.emplace_back(DEFAULT_FILAMENT_DIAMETER);
        }
    }

    const ConfigOptionInts *filament_HRC = config.option<ConfigOptionInts>("required_nozzle_HRC");
    if (filament_HRC != nullptr) {
        m_result.required_nozzle_HRC.clear();
        m_result.required_nozzle_HRC.resize(filament_HRC->values.size());
        for (size_t i = 0; i < filament_HRC->values.size(); ++i) { m_result.required_nozzle_HRC[i] = static_cast<float>(filament_HRC->values[i]); }
    }

    if (m_result.required_nozzle_HRC.size() < m_result.filaments_count) {
        for (size_t i = m_result.required_nozzle_HRC.size(); i < m_result.filaments_count; ++i) { m_result.required_nozzle_HRC.emplace_back(DEFAULT_FILAMENT_HRC);
        }
    }

    const ConfigOptionFloats* filament_densities = config.option<ConfigOptionFloats>("filament_density");
    if (filament_densities != nullptr) {
        m_result.filament_densities.clear();
        m_result.filament_densities.resize(filament_densities->values.size());
        for (size_t i = 0; i < filament_densities->values.size(); ++i) {
            m_result.filament_densities[i] = static_cast<float>(filament_densities->values[i]);
        }
    }

    if (m_result.filament_densities.size() < m_result.filaments_count) {
        for (size_t i = m_result.filament_densities.size(); i < m_result.filaments_count; ++i) {
            m_result.filament_densities.emplace_back(DEFAULT_FILAMENT_DENSITY);
        }
    }

    auto filament_maps = config.option<ConfigOptionInts>("filament_map");
    if (filament_maps != nullptr) {
        m_filament_maps = filament_maps->values;
        std::transform(m_filament_maps.begin(), m_filament_maps.end(), m_filament_maps.begin(), [](int value) {return value - 1; });
    }

    //BBS
    const ConfigOptionFloats* filament_costs = config.option<ConfigOptionFloats>("filament_cost");
    if (filament_costs != nullptr) {
        m_result.filament_costs.clear();
        m_result.filament_costs.resize(filament_costs->values.size());
        for (size_t i = 0; i < filament_costs->values.size(); ++i)
            m_result.filament_costs[i]=static_cast<float>(filament_costs->values[i]);
    }
    for (size_t i = m_result.filament_costs.size(); i < m_result.filaments_count; ++i) {
        m_result.filament_costs.emplace_back(DEFAULT_FILAMENT_COST);
    }

    //BBS
    const ConfigOptionInts* filament_vitrification_temperature = config.option<ConfigOptionInts>("temperature_vitrification");
    if (filament_vitrification_temperature != nullptr) {
        m_result.filament_vitrification_temperature.clear();
        m_result.filament_vitrification_temperature.resize(filament_vitrification_temperature->values.size());
        for (size_t i = 0; i < filament_vitrification_temperature->values.size(); ++i) {
            m_result.filament_vitrification_temperature[i] = static_cast<int>(filament_vitrification_temperature->values[i]);
        }
    }
    if (m_result.filament_vitrification_temperature.size() < m_result.filaments_count) {
        for (size_t i = m_result.filament_vitrification_temperature.size(); i < m_result.filaments_count; ++i) {
            m_result.filament_vitrification_temperature.emplace_back(DEFAULT_FILAMENT_VITRIFICATION_TEMPERATURE);
        }
    }

    const ConfigOptionPoints* extruder_offset = config.option<ConfigOptionPoints>("extruder_offset");
    const ConfigOptionBool* single_extruder_multi_material = config.option<ConfigOptionBool>("single_extruder_multi_material");
    const ConfigOptionBool* enable_prime_tower = config.option<ConfigOptionBool>("enable_prime_tower");
    if (enable_prime_tower == nullptr)
        enable_prime_tower = config.option<ConfigOptionBool>("wipe_tower");
    const ConfigOptionEnum<WipeTowerType>* wipe_tower_type = config.option<ConfigOptionEnum<WipeTowerType>>("wipe_tower_type");
    const ConfigOptionBool* enable_filament_ramming = config.option<ConfigOptionBool>("enable_filament_ramming");
    const bool is_semm = single_extruder_multi_material != nullptr && single_extruder_multi_material->getBool();
    const bool has_prime_tower = enable_prime_tower != nullptr && enable_prime_tower->getBool();
    const bool is_type2 = !m_machine.is_bambu() && (wipe_tower_type == nullptr || wipe_tower_type->value == WipeTowerType::Type2);
    const bool ramming_enabled = enable_filament_ramming == nullptr || enable_filament_ramming->getBool();
    m_track_retracted_filament = is_semm && m_result.filaments_count > 1 && has_prime_tower && is_type2 && ramming_enabled;
    if (m_track_retracted_filament) {
        if (const ConfigOptionFloat* parking_pos = config.option<ConfigOptionFloat>("parking_pos_retraction"); parking_pos != nullptr)
            m_parking_position = static_cast<float>(parking_pos->value);
        if (const ConfigOptionFloat* extra_load = config.option<ConfigOptionFloat>("extra_loading_move"); extra_load != nullptr)
            m_extra_loading_move = static_cast<float>(extra_load->value);
    }
    if (extruder_offset != nullptr) {
        //BBS: for single extruder multi material, only use the offset of first extruder
        if (single_extruder_multi_material != nullptr && single_extruder_multi_material->getBool()) {
            Vec2f offset = extruder_offset->values[0].cast<float>();
            m_extruder_offsets.resize(m_result.filaments_count);
            for (size_t i = 0; i < m_result.filaments_count; ++i) {
                m_extruder_offsets[i] = { offset(0), offset(1), 0.0f };
            }
        }
        else {
            m_extruder_offsets.resize(extruder_offset->values.size());
            for (size_t i = 0; i < extruder_offset->values.size(); ++i) {
                Vec2f offset = extruder_offset->values[i].cast<float>();
                m_extruder_offsets[i] = { offset(0), offset(1), 0.0f };
            }
        }
    }

    if (m_extruder_offsets.size() < m_result.filaments_count) {
        for (size_t i = m_extruder_offsets.size(); i < m_result.filaments_count; ++i) {
            m_extruder_offsets.emplace_back(DEFAULT_EXTRUDER_OFFSET);
        }
    }

    // BBS
    const ConfigOptionStrings* filament_colour = config.option<ConfigOptionStrings>("filament_colour");
    if (filament_colour != nullptr && filament_colour->values.size() == m_result.extruder_colors.size()) {
        for (size_t i = 0; i < m_result.extruder_colors.size(); ++i) {
            if (m_result.extruder_colors[i].empty())
                m_result.extruder_colors[i] = filament_colour->values[i];
        }
    }

    if (m_result.extruder_colors.size() < m_result.filaments_count) {
        for (size_t i = m_result.extruder_colors.size(); i < m_result.filaments_count; ++i) {
            m_result.extruder_colors.emplace_back(std::string());
        }
    }

    // replace missing values with default
    for (size_t i = 0; i < m_result.extruder_colors.size(); ++i) {
        if (m_result.extruder_colors[i].empty())
            m_result.extruder_colors[i] = "#FF8000";
    }

    m_extruder_colors.resize(m_result.extruder_colors.size());
    for (size_t i = 0; i < m_result.extruder_colors.size(); ++i) {
        m_extruder_colors[i] = static_cast<unsigned char>(i);
    }

    m_extruder_temps.resize(m_result.filaments_count);

    const ConfigOptionFloat* machine_load_filament_time = config.option<ConfigOptionFloat>("machine_load_filament_time");
    if (machine_load_filament_time != nullptr)
        m_time_processor.filament_load_times = static_cast<float>(machine_load_filament_time->value);

    const ConfigOptionFloat* machine_unload_filament_time = config.option<ConfigOptionFloat>("machine_unload_filament_time");
    if (machine_unload_filament_time != nullptr)
        m_time_processor.filament_unload_times = static_cast<float>(machine_unload_filament_time->value);

    const ConfigOptionFloat* machine_tool_change_time = config.option<ConfigOptionFloat>("machine_tool_change_time");
    if (machine_tool_change_time != nullptr)
        m_time_processor.machine_tool_change_time = static_cast<float>(machine_tool_change_time->value);

    if (m_flavor == gcfMarlinLegacy || m_flavor == gcfMarlinFirmware || m_flavor == gcfKlipper) {
        const ConfigOptionFloats* machine_max_acceleration_x = config.option<ConfigOptionFloats>("machine_max_acceleration_x");
        if (machine_max_acceleration_x != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_x.values = machine_max_acceleration_x->values;

        const ConfigOptionFloats* machine_max_acceleration_y = config.option<ConfigOptionFloats>("machine_max_acceleration_y");
        if (machine_max_acceleration_y != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_y.values = machine_max_acceleration_y->values;

        const ConfigOptionFloats* machine_max_acceleration_z = config.option<ConfigOptionFloats>("machine_max_acceleration_z");
        if (machine_max_acceleration_z != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_z.values = machine_max_acceleration_z->values;

        const ConfigOptionFloats* machine_max_acceleration_e = config.option<ConfigOptionFloats>("machine_max_acceleration_e");
        if (machine_max_acceleration_e != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_e.values = machine_max_acceleration_e->values;

        const ConfigOptionFloats* machine_max_speed_x = config.option<ConfigOptionFloats>("machine_max_speed_x");
        if (machine_max_speed_x != nullptr)
            m_time_processor.machine_limits.machine_max_speed_x.values = machine_max_speed_x->values;

        const ConfigOptionFloats* machine_max_speed_y = config.option<ConfigOptionFloats>("machine_max_speed_y");
        if (machine_max_speed_y != nullptr)
            m_time_processor.machine_limits.machine_max_speed_y.values = machine_max_speed_y->values;

        const ConfigOptionFloats* machine_max_speed_z = config.option<ConfigOptionFloats>("machine_max_speed_z");
        if (machine_max_speed_z != nullptr)
            m_time_processor.machine_limits.machine_max_speed_z.values = machine_max_speed_z->values;

        const ConfigOptionFloats* machine_max_speed_e = config.option<ConfigOptionFloats>("machine_max_speed_e");
        if (machine_max_speed_e != nullptr)
            m_time_processor.machine_limits.machine_max_speed_e.values = machine_max_speed_e->values;

        const ConfigOptionFloats* machine_max_jerk_x = config.option<ConfigOptionFloats>("machine_max_jerk_x");
        if (machine_max_jerk_x != nullptr)
            m_time_processor.machine_limits.machine_max_jerk_x.values = machine_max_jerk_x->values;

        const ConfigOptionFloats* machine_max_jerk_y = config.option<ConfigOptionFloats>("machine_max_jerk_y");
        if (machine_max_jerk_y != nullptr)
            m_time_processor.machine_limits.machine_max_jerk_y.values = machine_max_jerk_y->values;

        const ConfigOptionFloats* machine_max_jerk_z = config.option<ConfigOptionFloats>("machine_max_jerk_z");
        if (machine_max_jerk_z != nullptr)
            m_time_processor.machine_limits.machine_max_jerk_z.values = machine_max_jerk_z->values;

        const ConfigOptionFloats* machine_max_jerk_e = config.option<ConfigOptionFloats>("machine_max_jerk_e");
        if (machine_max_jerk_e != nullptr)
            m_time_processor.machine_limits.machine_max_jerk_e.values = machine_max_jerk_e->values;

          const ConfigOptionFloats* machine_max_junction_deviation = config.option<ConfigOptionFloats>("machine_max_junction_deviation");
        if (machine_max_junction_deviation != nullptr)
              m_time_processor.machine_limits.machine_max_junction_deviation.values = machine_max_junction_deviation->values;

        const ConfigOptionFloats* machine_max_acceleration_extruding = config.option<ConfigOptionFloats>("machine_max_acceleration_extruding");
        if (machine_max_acceleration_extruding != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_extruding.values = machine_max_acceleration_extruding->values;

        const ConfigOptionFloats* machine_max_acceleration_retracting = config.option<ConfigOptionFloats>("machine_max_acceleration_retracting");
        if (machine_max_acceleration_retracting != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_retracting.values = machine_max_acceleration_retracting->values;


        // Legacy Marlin does not have separate travel acceleration, it uses the 'extruding' value instead.
        const ConfigOptionFloats* machine_max_acceleration_travel = config.option<ConfigOptionFloats>(m_flavor == gcfMarlinLegacy || m_flavor == gcfKlipper
                                                                                                    ? "machine_max_acceleration_extruding"
                                                                                                    : "machine_max_acceleration_travel");
        if (machine_max_acceleration_travel != nullptr)
            m_time_processor.machine_limits.machine_max_acceleration_travel.values = machine_max_acceleration_travel->values;


        const ConfigOptionFloats* machine_min_extruding_rate = config.option<ConfigOptionFloats>("machine_min_extruding_rate");
        if (machine_min_extruding_rate != nullptr)
            m_time_processor.machine_limits.machine_min_extruding_rate.values = machine_min_extruding_rate->values;

        const ConfigOptionFloats* machine_min_travel_rate = config.option<ConfigOptionFloats>("machine_min_travel_rate");
        if (machine_min_travel_rate != nullptr)
            m_time_processor.machine_limits.machine_min_travel_rate.values = machine_min_travel_rate->values;
    }

    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        float max_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_extruding, i);
        m_time_processor.machines[i].max_acceleration = max_acceleration;
        m_time_processor.machines[i].acceleration     = (max_acceleration > 0.0f) ? max_acceleration : DEFAULT_ACCELERATION;
        float max_retract_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_retracting, i);
        m_time_processor.machines[i].max_retract_acceleration = max_retract_acceleration;
        m_time_processor.machines[i].retract_acceleration     = (max_retract_acceleration > 0.0f) ? max_retract_acceleration :
                                                                                                    DEFAULT_RETRACT_ACCELERATION;
        float max_travel_acceleration = get_option_value(m_time_processor.machine_limits.machine_max_acceleration_travel, i);
        m_time_processor.machines[i].max_travel_acceleration = max_travel_acceleration;
        m_time_processor.machines[i].travel_acceleration     = (max_travel_acceleration > 0.0f) ? max_travel_acceleration :
                                                                                                  DEFAULT_TRAVEL_ACCELERATION;
    }

    const ConfigOptionFloat* initial_layer_print_height = config.option<ConfigOptionFloat>("initial_layer_print_height");
    if (initial_layer_print_height != nullptr)
        m_first_layer_height = std::abs(initial_layer_print_height->value);

    const ConfigOptionFloat* printable_height = config.option<ConfigOptionFloat>("printable_height");
    if (printable_height != nullptr)
        m_result.printable_height = printable_height->value;

    const ConfigOptionBool* spiral_vase = config.option<ConfigOptionBool>("spiral_mode");
    if (spiral_vase != nullptr) {
        m_detect_layer_based_on_tag = spiral_vase->value;
        m_result.spiral_vase_mode = spiral_vase->value;
    }

    const ConfigOptionBool* has_scarf_joint_seam = config.option<ConfigOptionBool>("has_scarf_joint_seam");
    if (has_scarf_joint_seam != nullptr)
        m_detect_layer_based_on_tag = m_detect_layer_based_on_tag || has_scarf_joint_seam->value;

    const ConfigOptionBool* manual_filament_change = config.option<ConfigOptionBool>("manual_filament_change");
    if (manual_filament_change != nullptr)
        m_manual_filament_change = manual_filament_change->value;

    const ConfigOptionEnumGeneric *bed_type = config.option<ConfigOptionEnumGeneric>("curr_bed_type");
    if (bed_type != nullptr)
        m_result.bed_type = (BedType)bed_type->value;


    const ConfigOptionFloat* z_offset = config.option<ConfigOptionFloat>("z_offset");
    if (z_offset != nullptr)
        m_z_offset = z_offset->value;

    // Reprocessing an existing g-code (from-previous reload / imported g-code) reaches apply_config
    // through this DynamicPrintConfig overload; rebuild the per-filament nozzle grouping onto the
    // result so the multi-nozzle device GUI can map filaments to physical nozzles. The normal
    // streaming export uses the PrintConfig overload and hands the live grouping over separately, so
    // it is intentionally not touched here.
    ensure_nozzle_group_result(static_cast<int>(m_result.filaments_count), config);
}

void GCodeProcessor::reset()
{
    m_units = EUnits::Millimeters;
    m_global_positioning_type = EPositioningType::Absolute;
    m_e_local_positioning_type = EPositioningType::Absolute;
    m_extruder_offsets = std::vector<Vec3f>(MIN_EXTRUDERS_COUNT, Vec3f::Zero());
    m_flavor = gcfRepRapSprinter;
    m_nozzle_volume = std::vector<float>(MAXIMUM_EXTRUDER_NUMBER, 0.f);

    m_start_position = { 0.0f, 0.0f, 0.0f, 0.0f };
    m_end_position = { 0.0f, 0.0f, 0.0f, 0.0f };
    m_origin = { 0.0f, 0.0f, 0.0f, 0.0f };
    m_axis_position_known = { false, false, false };
    m_axis_origin_known = { true, true, true };
    m_processing_homing_move = false;
    m_exclusion_volume_path_checker.clear();
    m_cached_position.reset();
    m_klipper_gcode_states.clear();
    m_wiping = false;
    m_flushing = false;
    m_virtual_flushing = false;
    m_wipe_tower = false;
    m_track_retracted_filament = false;
    m_parking_position = 0.0f;
    m_extra_loading_move = 0.0f;
    // reset SKIPPABLE tracking + the collected ranges (stored on the member; see run_post_process).
    m_skippable = false;
    m_skippable_type = SkipType::stNone;
    m_skippable_blocks.clear();
    // reset the first-pass usage-block state (rebuilt each run_post_process).
    m_filament_blocks.clear();
    m_extruder_blocks.clear();
    m_machine_start_gcode_end_line_id = (unsigned int) (-1);
    m_machine_end_gcode_start_line_id = (unsigned int) (-1);
    m_skip_end_gcode_delays = false;
    m_remaining_volume = std::vector<float>(MAXIMUM_EXTRUDER_NUMBER, 0.f);

    m_line_id = 0;
    m_last_line_id = 0;
    m_feedrate = 0.0f;
    m_width = 0.0f;
    m_height = 0.0f;
    m_forced_width = 0.0f;
    m_forced_height = 0.0f;
    m_mm3_per_mm = 0.0f;
    m_travel_dist = 0.0f;
    m_fan_speed = 0.0f;
    m_z_offset = 0.0f;
    m_pressure_advance = 0.0f;
    // Orca: Imported G-code without overhang tags is treated as fully supported.
    m_overhang_percentage = 0.0f;
    m_overhang_z_distance = 0.0f;
    m_overhang_profile.clear();
    m_overhang_profile_samples = 0;
    m_open_overhang_line_profile = 0;

    m_extrusion_role = erNone;

    m_filament_id = std::vector<unsigned char>(MAXIMUM_EXTRUDER_NUMBER, static_cast<unsigned char>(-1));
    m_last_filament_id = std::vector<unsigned char>(MAXIMUM_EXTRUDER_NUMBER, static_cast<unsigned char>(-1));
    m_extruder_id = static_cast<unsigned char>(-1);
    m_selected_tool = -1;
    // clear the multi-nozzle occupancy tracker between slices (the richer hotend-change model's only
    // mutable state). Inert for the single-nozzle fleet (never populated).
    m_nozzle_status_recorder = MultiNozzleUtils::NozzleStatusRecorder{};
    // drop the slot-resolution context and its cached slot; re-seeded per export.
    m_nozzle_group_result.reset();
    m_machine_config_idx = 0;
    m_extruder_colors.resize(MIN_EXTRUDERS_COUNT);
    for (size_t i = 0; i < MIN_EXTRUDERS_COUNT; ++i) {
        m_extruder_colors[i] = static_cast<unsigned char>(i);
    }
    m_extruder_temps.resize(MIN_EXTRUDERS_COUNT);
    for (size_t i = 0; i < MIN_EXTRUDERS_COUNT; ++i) {
        m_extruder_temps[i] = 0.0f;
    }

    m_physical_extruder_map.clear();
    m_is_imex = false;
    m_extruder_max_nozzle_count = { 1 };

    // reset pre-heat / pre-cool injector estimator inputs to defaults. Repopulated by apply_config
    // each slice.
    m_filament_types.clear();
    m_nozzle_diameter.clear();
    m_hotend_cooling_rate = m_hotend_heating_rate = { 2.f };
    m_hotend_cooling_rate_on_rack = { 2.f };
    m_filament_pre_cooling_temp = { 0 };
    m_filament_preheat_temperature_delta.clear();
    m_min_temperature_when_ec.clear();
    m_enable_pre_heating = false;
    m_handle_hotend_as_extruder = false;
    m_has_filament_switcher = false;

    m_highest_bed_temp = 0;

    m_extruded_last_z = 0.0f;
    m_zero_layer_height = 0.0f;
    m_first_layer_height = 0.0f;
    m_processing_start_custom_gcode = false;
    m_in_config_block = false;
    m_g1_line_id = 0;
    m_layer_id = 0;
    m_cp_color.reset();
    m_mass_locator = nullptr;
    m_seams_detector.reset();
    m_outer_overhang_pending = false;
    m_outer_overhang_candidate = false;

    m_producer = EProducer::Unknown;
    m_header_filaments.clear();

    m_time_processor.reset();
    m_used_filaments.reset();

    m_result.reset();
    m_result.id = next_result_id(s_result_id);

    m_last_default_color_id = 0;

    m_options_z_corrector.reset();

    m_detect_layer_based_on_tag = false;

    m_seams_count = 0;
    m_g29_time_added = false;
    m_measure_g29_time = false;
    m_preheat_time = 0.f;
    m_preheat_steps = 1;
}

static inline const char* skip_whitespaces(const char *begin, const char *end) {
    for (; begin != end && (*begin == ' ' || *begin == '\t'); ++ begin);
    return begin;
}

static inline const char* remove_eols(const char *begin, const char *end) {
    for (; begin != end && (*(end - 1) == '\r' || *(end - 1) == '\n'); -- end);
    return end;
}

DynamicConfig GCodeProcessor::export_config_for_render() const
{
    DynamicConfig config;
    config.set_key_value("filament_colour", new ConfigOptionStrings(m_parser.get_config().filament_colour.values));
    config.set_key_value("filament_is_support", new ConfigOptionBools(m_parser.get_config().filament_is_support.values));
    config.set_key_value("filament_type", new ConfigOptionStrings(m_parser.get_config().filament_type.values));
    config.set_key_value("filament_map", new ConfigOptionInts(m_parser.get_config().filament_map.values));
    // The tool position readout shows coordinates with the precision the file was exported with.
    config.set_key_value("high_precision_gcode", new ConfigOptionBool(m_parser.get_config().high_precision_gcode.value));
    // += clones the options; apply() would need a definition this config does not have.
    config += m_belt_render_config;
    return config;
}

// Load a G-code into a stand-alone G-code viewer.
// throws CanceledException through print->throw_if_canceled() (sent by the caller as callback).
void GCodeProcessor::process_file(const std::string& filename, std::function<void()> cancel_callback)
{
    CNumericLocalesSetter locales_setter;

    // pre-processing
    // parse the gcode file to detect its producer and the filaments its header lists as used
    {
        // The custom file start G-code comes before the header and can name the slicer and hold commands, so look for the
        // header past them. A file without one stops after this many lines.
        size_t lines_left  = 1000;
        bool   in_header   = false;
        bool   header_read = false;
        m_parser.parse_file_raw(filename, [&](GCodeReader& reader, const char *begin, const char *end) {
            bool config_read = false;
            begin = skip_whitespaces(begin, end);
            if (begin != end && *begin == ';') {
                // Comment.
                begin = skip_whitespaces(++ begin, end);
                end   = remove_eols(begin, end);
                const std::string_view      comment(begin, end - begin);
                static constexpr const char filament_list[] = "filament: ";
                if (m_producer == EProducer::Unknown)
                    detect_producer(comment);
                else
                    config_read = boost::contains(comment, "CONFIG_BLOCK_END");
                if (boost::contains(comment, "HEADER_BLOCK_START")) {
                    in_header = true;
                } else if (in_header && boost::starts_with(comment, filament_list)) {
                    std::istringstream ids(std::string(comment.substr(std::strlen(filament_list))));
                    for (unsigned int id = 0; ids >> id; ids.ignore())
                        if (id > 0)
                            m_header_filaments.push_back(id - 1);
                    header_read = true;
                } else if (in_header && boost::contains(comment, "HEADER_BLOCK_END")) {
                    header_read = true;
                }
            }
            if (m_producer != EProducer::Unknown && (header_read || config_read || (!in_header && -- lines_left == 0)))
                m_parser.quit_parsing();
        });
        m_parser.reset();

        // if the gcode was produced by OrcaSlicer,
        // extract the config from it
        if (m_producer == EProducer::OrcaSlicer || m_producer == EProducer::Slic3rPE || m_producer == EProducer::Slic3r) {
            DynamicPrintConfig config;
            config.apply(FullPrintConfig::defaults());
            // Silently substitute unknown values by new ones for loading configurations from OrcaSlicer's own G-code.
            // Showing substitution log or errors may make sense, but we are not really reading many values from the G-code config,
            // thus a probability of incorrect substitution is low and the G-code viewer is a consumer-only anyways.
            config.load_from_gcode_file(filename, ForwardCompatibilitySubstitutionRule::EnableSilent);

            // Get the correct printer vendor based on the `printer_model` field
            auto printer_model_opt = config.opt<ConfigOptionString>("printer_model");
            if (printer_model_opt && !printer_model_opt->value.empty()) {
                // TODO: Orca hack, proper vendor check?
                m_machine = Machine::from_bambu_flag(boost::starts_with(printer_model_opt->value, "Bambu Lab"));
            }

            ConfigOptionStrings *filament_color = config.opt<ConfigOptionStrings>("filament_colour");
            ConfigOptionInts    *filament_map   = config.opt<ConfigOptionInts>("filament_map", true);
            if (filament_color && filament_color->size() != filament_map->size()) {
                filament_map->values.resize(filament_color->size(), 1);
            }

            apply_config(config);
        }
        else if (m_producer == EProducer::Simplify3D)
            apply_config_simplify3d(filename);
        else if (m_producer == EProducer::SuperSlicer)
            apply_config_superslicer(filename);
    }

    // process gcode
    m_result.filename = filename;
    m_result.id = next_result_id(s_result_id);
    initialize_result_moves();
    size_t parse_line_callback_cntr = 10000;
    m_parser.parse_file(filename, [this, cancel_callback, &parse_line_callback_cntr](GCodeReader& reader, const GCodeReader::GCodeLine& line) {
        if (-- parse_line_callback_cntr == 0) {
            // Don't call the cancel_callback() too often, do it every at every 10000'th line.
            parse_line_callback_cntr = 10000;
            if (cancel_callback)
                cancel_callback();
        }
        this->process_gcode_line(line, true);
    }, m_result.lines_ends);

    // Don't post-process the G-code to update time stamps.
    this->finalize(false);
}

void GCodeProcessor::initialize(const std::string& filename)
{
    assert(is_decimal_separator_point());

    // process gcode
    m_result.filename = filename;
    m_result.id = next_result_id(s_result_id);
}

void GCodeProcessor::process_buffer(const std::string &buffer)
{
    //FIXME maybe cache GCodeLine gline to be over multiple parse_buffer() invocations.
    m_parser.parse_buffer(buffer, [this](GCodeReader&, const GCodeReader::GCodeLine& line) {
        this->process_gcode_line(line, false);
    });
}

void GCodeProcessor::process_buffer(const GCodeReader::ParsedBuffer& buffer, std::vector<ExtrusionMass>& masses, SpareBlocks* spare_blocks)
{
    masses.clear();
    const ScopeGuard restore([this]() { m_pending_masses = nullptr; SpareBlocks::current = nullptr; });
    m_pending_masses     = &masses;
    SpareBlocks::current = spare_blocks;
    buffer.for_each_line([this](const GCodeReader::GCodeLine& line) { this->process_gcode_line(line, false); });
}

void GCodeProcessor::add_masses(const std::vector<ExtrusionMass>& masses)
{
    for (const ExtrusionMass& extrusion : masses)
        add_mass(extrusion);
}

void GCodeProcessor::configure_exclusion_volume_path_check(const PrintConfig &config)
{
    m_exclusion_volume_path_checker.configure(config);
}

GCodeProcessor::PositionState GCodeProcessor::get_current_position() const
{
    PositionState state;
    state.position = Vec3d(m_end_position[X], m_end_position[Y], m_end_position[Z]);
    state.axis_known = m_axis_position_known;
    return state;
}

void GCodeProcessor::update_exclusion_volume_path_check_result()
{
    m_result.exclusion_volume_path_checked = m_exclusion_volume_path_checker.configured();
    const ExclusionVolumePathCheckResult &check = m_exclusion_volume_path_checker.result();
    m_result.exclusion_volume_path_conflict = check.has_any_conflict;
    m_result.exclusion_volume_travel_conflict = check.has_travel_conflict;
    m_result.exclusion_volume_extrusion_conflict = check.has_extrusion_conflict;
    m_result.exclusion_volume_other_motion_conflict = check.has_other_motion_conflict;

    if (!check.first_hit)
        return;

    const ExclusionVolumePathHit &hit = *check.first_hit;
    m_result.exclusion_volume_conflict_gcode_id = hit.gcode_id;
    m_result.exclusion_volume_conflict_move_id = hit.move_id;
    m_result.exclusion_volume_conflict_move_type = static_cast<EMoveType>(hit.source_move_type);
    m_result.exclusion_volume_conflict_extruder_id = hit.extruder_id;
    m_result.exclusion_volume_conflict_region_id = hit.region_id;
    m_result.exclusion_volume_conflict_used_unknown_z = hit.used_unknown_z;
}

void GCodeProcessor::finalize(bool post_process)
{
    m_result.z_offset = m_z_offset;
    finalize_object_masses();

    // update width/height of wipe moves
    for (GCodeProcessorResult::MoveVertex& move : m_result.moves) {
        if (move.type == EMoveType::Wipe) {
            move.width = Wipe_Width;
            move.height = Wipe_Height;
        }
    }

    // Orca: final pass -- also drains any filament-change delay still buffered because
    // calculate_time early-returns with fewer than two queued blocks (see calculate_time).
    calculate_time(m_result, 0, 0.0f, EMoveType::Noop, /*is_final=*/true);

    // process the time blocks
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        TimeMachine::CustomGCodeTime& gcode_time = machine.gcode_time;
        if (gcode_time.needed && gcode_time.cache != 0.0f)
            gcode_time.times.push_back({ CustomGCode::ColorChange, gcode_time.cache });
    }

    m_used_filaments.process_caches(this);

    update_estimated_times_stats();

    m_result.initial_layer_time = get_first_layer_time(PrintEstimatedStatistics::ETimeMode::Normal);

    if (post_process){
        run_post_process();
        // Additive pre-heat/pre-cool injection second pass. Gated on m_enable_pre_heating so the
        // byte-frozen fleet (X1/P1/A1/H2S) never enters it. When the injector produces no lines the
        // InsertedLinesMap is empty, so this is a byte-for-byte identity rewrite; it exercises the
        // merge/offset machinery on the multi-nozzle fleet (H2D/X2D/H2D-Pro/H2C).
        if (m_enable_pre_heating)
            run_second_pass_injection();
    }
    update_exclusion_volume_path_check_result();
    //BBS: update slice warning
    update_slice_warnings();
}

double GCodeProcessor::get_time(PrintEstimatedStatistics::ETimeMode mode) const
{
    return (mode < PrintEstimatedStatistics::ETimeMode::Count) ? m_time_processor.machines[static_cast<size_t>(mode)].time : 0.0;
}

float GCodeProcessor::get_prepare_time(PrintEstimatedStatistics::ETimeMode mode) const
{
    return (mode < PrintEstimatedStatistics::ETimeMode::Count) ? m_time_processor.machines[static_cast<size_t>(mode)].prepare_time : 0.0f;
}

std::string GCodeProcessor::get_time_dhm(PrintEstimatedStatistics::ETimeMode mode) const
{
    return (mode < PrintEstimatedStatistics::ETimeMode::Count) ? get_short_time_dhms(float(m_time_processor.machines[static_cast<size_t>(mode)].time)) : std::string("N/A");
}

std::vector<std::pair<CustomGCode::Type, std::pair<float, float>>> GCodeProcessor::get_custom_gcode_times(PrintEstimatedStatistics::ETimeMode mode, bool include_remaining) const
{
    std::vector<std::pair<CustomGCode::Type, std::pair<float, float>>> ret;
    if (mode < PrintEstimatedStatistics::ETimeMode::Count) {
        const TimeMachine& machine = m_time_processor.machines[static_cast<size_t>(mode)];
        float total_time = 0.0f;
        for (const auto& [type, time] : machine.gcode_time.times) {
            float remaining = include_remaining ? machine.time - total_time : 0.0f;
            ret.push_back({ type, { time, remaining } });
            total_time += time;
        }
    }
    return ret;
}

ConfigSubstitutions load_from_superslicer_gcode_file(const std::string& filename, DynamicPrintConfig& config, ForwardCompatibilitySubstitutionRule compatibility_rule)
{
    // for reference, see: ConfigBase::load_from_gcode_file()

    boost::nowide::ifstream ifs(filename);

    auto                      header_end_pos = ifs.tellg();
    ConfigSubstitutionContext substitutions_ctxt(compatibility_rule);
    size_t                    key_value_pairs = 0;

    ifs.seekg(0, ifs.end);
    auto file_length = ifs.tellg();
    auto data_length = std::min<std::fstream::pos_type>(65535, file_length - header_end_pos);
    ifs.seekg(file_length - data_length, ifs.beg);
    std::vector<char> data(size_t(data_length) + 1, 0);
    ifs.read(data.data(), data_length);
    ifs.close();
    key_value_pairs = ConfigBase::load_from_gcode_string_legacy(config, data.data(), substitutions_ctxt);

    if (key_value_pairs < 80)
        throw Slic3r::RuntimeError(format(_u8L("Suspiciously low number of configuration values extracted from %1%: %2%"), filename, key_value_pairs));

    return std::move(substitutions_ctxt.substitutions);
}

void GCodeProcessor::apply_config_superslicer(const std::string& filename)
{
    DynamicPrintConfig config;
    config.apply(FullPrintConfig::defaults());
    load_from_superslicer_gcode_file(filename, config, ForwardCompatibilitySubstitutionRule::EnableSilent);
    apply_config(config);
}

float GCodeProcessor::get_first_layer_time(PrintEstimatedStatistics::ETimeMode mode) const
{
    return (mode < PrintEstimatedStatistics::ETimeMode::Count) ? m_time_processor.machines[static_cast<size_t>(mode)].first_layer_time : 0.0f;
}

void GCodeProcessor::apply_config_simplify3d(const std::string& filename)
{
    struct BedSize
    {
        double x{ 0.0 };
        double y{ 0.0 };

        bool is_defined() const { return x > 0.0 && y > 0.0; }
    };

    BedSize bed_size;
    bool    producer_detected = false;

    m_parser.parse_file_raw(filename, [this, &bed_size, &producer_detected](GCodeReader& reader, const char* begin, const char* end) {

        auto extract_double = [](const std::string_view cmt, const std::string& key, double& out) {
            size_t pos = cmt.find(key);
            if (pos != cmt.npos) {
                pos = cmt.find(',', pos);
                if (pos != cmt.npos) {
                    out = string_to_double_decimal_point(cmt.substr(pos+1));
                    return true;
                }
            }
            return false;
        };

        auto extract_floats = [](const std::string_view cmt, const std::string& key, std::vector<float>& out) {
            size_t pos = cmt.find(key);
            if (pos != cmt.npos) {
                pos = cmt.find(',', pos);
                if (pos != cmt.npos) {
                    const std::string_view data_str = cmt.substr(pos + 1);
                    std::vector<std::string> values_str;
                    boost::split(values_str, data_str, boost::is_any_of("|,"), boost::token_compress_on);
                    for (const std::string& s : values_str) {
                        out.emplace_back(static_cast<float>(string_to_double_decimal_point(s)));
                    }
                    return true;
                }
            }
            return false;
        };

        begin = skip_whitespaces(begin, end);
        end   = remove_eols(begin, end);
        if (begin != end) {
            if (*begin == ';') {
                // Comment.
                begin = skip_whitespaces(++ begin, end);
                if (begin != end) {
                    std::string_view comment(begin, end - begin);
                    if (producer_detected) {
                        if (bed_size.x == 0.0 && comment.find("strokeXoverride") != comment.npos)
                            extract_double(comment, "strokeXoverride", bed_size.x);
                        else if (bed_size.y == 0.0 && comment.find("strokeYoverride") != comment.npos)
                            extract_double(comment, "strokeYoverride", bed_size.y);
                        else if (comment.find("filamentDiameters") != comment.npos) {
                            m_result.filament_diameters.clear();
                            extract_floats(comment, "filamentDiameters", m_result.filament_diameters);
                        } else if (comment.find("filamentDensities") != comment.npos) {
                            m_result.filament_densities.clear();
                            extract_floats(comment, "filamentDensities", m_result.filament_densities);
                        } else if (comment.find("extruderDiameter") != comment.npos) {
                            std::vector<float> extruder_diameters;
                            extract_floats(comment, "extruderDiameter", extruder_diameters);
                            m_result.filaments_count = extruder_diameters.size();
                        }
                    } else if (boost::starts_with(comment, "G-Code generated by Simplify3D(R)"))
                        producer_detected = true;
                }
            } else {
                // Some non-empty G-code line detected, stop parsing config comments.
                reader.quit_parsing();
            }
        }
    });

    if (m_result.filaments_count == 0)
        m_result.filaments_count = std::max<size_t>(1, std::min(m_result.filament_diameters.size(), m_result.filament_densities.size()));

    if (bed_size.is_defined()) {
        m_result.printable_area = {
            { 0.0, 0.0 },
            { bed_size.x, 0.0 },
            { bed_size.x, bed_size.y },
            { 0.0, bed_size.y }
        };
    }
}

void GCodeProcessor::process_gcode_line(const GCodeReader::GCodeLine& line, bool producers_enabled)
{
/* std::cout << line.raw() << std::endl; */

    ++m_line_id;

    // update start position
    m_start_position = m_end_position;

    const std::string_view cmd = line.cmd();
    // Nearly all lines are G1 lines, skip the search for the command.
    if (cmd == "G1") {
        process_G1(line);
        return;
    }
    if (m_flavor == gcfKlipper)
    {
        if (ascii_iequals(cmd, "SET_VELOCITY_LIMIT"))
        {
            process_SET_VELOCITY_LIMIT(line);
            return;
        }
// ORCA: Add Pressure Advance visualization support
        if (ascii_iequals(cmd, "SET_PRESSURE_ADVANCE"))
        {
            process_SET_PRESSURE_ADVANCE(line);
            return;
        }
        if (ascii_iequals(cmd, "SAVE_GCODE_STATE"))
        {
            process_SAVE_GCODE_STATE(line);
            return;
        }
        if (ascii_iequals(cmd, "RESTORE_GCODE_STATE"))
        {
            process_RESTORE_GCODE_STATE(line);
            return;
        }
    }

    if (cmd.length() > 1) {
        // process command lines
        m_command_processor.process_comand(cmd, line);
    }
    else {
        // Orca: skip the indentation before the ';', as parse_file() does when a .gcode file is opened, so an
        // indented ";VG1" or tag (e.g. inside a custom G-code {if} block) is processed like an unindented one.
        const std::string &raw = line.raw();
        const char *raw_end = raw.data() + raw.size();
        const char *comment_begin = skip_whitespaces(raw.data(), raw_end);
        const std::string_view comment(comment_begin, raw_end - comment_begin);
        if (comment.length() > 2 && comment.front() == ';')
        {
            std::string comment_content(comment.substr(1)); // only format like ";V{cmd}" is valid
            if (comment_content[0] == 'V' || comment_content[0] == 'v') {
                GCodeReader reader;
                GCodeReader::GCodeLine new_line;
                reader.parse_line(comment_content, [&new_line](const auto& greader, const auto& gline) {
                    new_line = gline;
                    });
                m_command_processor.process_comand(new_line.cmd(), new_line);
            }
            else {
                // Process tags embedded into comments. Tag comments always start at the start of a line
                // with a comment and continue with a tag without any whitespace separator.
                process_tags(comment_content, producers_enabled);
            }
        }
    }
}

int GCodeProcessor::get_gcode_last_filament(const std::string& gcode_str)
{
    int str_size = gcode_str.size();
    int start_index = 0;
    int end_index = 0;
    int out_filament = -1;
    while (end_index < str_size) {
        if (gcode_str[end_index] != '\n') {
            end_index++;
            continue;
        }

        if (end_index > start_index) {
            std::string line_str = gcode_str.substr(start_index, end_index - start_index);
            line_str.erase(0, line_str.find_first_not_of(" "));
            line_str.erase(line_str.find_last_not_of(" ") + 1);
            if (line_str.empty() || line_str[0] != 'T') {
                start_index = end_index + 1;
                end_index = start_index;
                continue;
            }

            int out = -1;
            if (parse_number(line_str.substr(1), out) && out >= 0 && out < 255)
                out_filament = out;
        }

        start_index = end_index + 1;
        end_index = start_index;
    }

    return out_filament;
}

//BBS: get last z position from gcode
bool GCodeProcessor::get_last_z_from_gcode(const std::string& gcode_str, double& z)
{
    int str_size = gcode_str.size();
    int start_index = 0;
    int end_index = 0;
    bool is_z_changed = false;
    while (end_index < str_size) {
        //find a full line
        if (gcode_str[end_index] != '\n') {
            end_index++;
            continue;
        }
        //parse the line
        if (end_index > start_index) {
            std::string line_str = gcode_str.substr(start_index, end_index - start_index);
            line_str.erase(0, line_str.find_first_not_of(" "));
            line_str.erase(line_str.find_last_not_of(";") + 1);
            line_str.erase(line_str.find_last_not_of(" ") + 1);

            //command which may have z movement
            if (line_str.size() > 4 && (line_str.find("G0 ") == 0
                                       || line_str.find("G1 ") == 0
                                       || line_str.find("G2 ") == 0
                                       || line_str.find("G3 ") == 0))
            {
                auto z_pos = line_str.find(" Z");
                double temp_z = 0;
                if (z_pos != line_str.npos
                    && z_pos + 2 < line_str.size()) {
                    // Try to parse the numeric value.
                    std::string z_sub = line_str.substr(z_pos + 2);
                    char* c = &z_sub[0];
                    char* end = c + sizeof(z_sub.c_str());

                    auto is_end_of_word = [](char c) {
                        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0 || c == ';';
                    };

                    auto [pend, ec] = fast_float::from_chars(c, end, temp_z);
                    if (pend != c && is_end_of_word(*pend)) {
                        // The axis value has been parsed correctly.
                        z = temp_z;
                        is_z_changed = true;
                    }
                }
            }
        }
        //loop to handle next line
        start_index = end_index + 1;
        end_index = start_index;
    }
    return is_z_changed;
}

bool GCodeProcessor::get_last_position_from_gcode(const std::string &gcode_str, Vec3f &pos)
{
    int  str_size     = gcode_str.size();
    int  start_index  = 0;
    int  end_index    = 0;
    bool is_z_changed = false;
    while (end_index < str_size) {
        // find a full line
        if (gcode_str[end_index] != '\n') {
            end_index++;
            continue;
        }
        // parse the line
        if (end_index > start_index) {
            std::string line_str = gcode_str.substr(start_index, end_index - start_index);
            line_str.erase(0, line_str.find_first_not_of(" "));
            line_str.erase(line_str.find_last_not_of(";") + 1);
            line_str.erase(line_str.find_last_not_of(" ") + 1);

            // command which may have z movement
            if (line_str.size() > 5 && (line_str.find("G0 ") == 0 || line_str.find("G1 ") == 0 || line_str.find("G2 ") == 0 || line_str.find("G3 ") == 0)) {
                {
                    float &x      = pos.x();
                    auto   z_pos  = line_str.find(" X");
                    float  temp_z = 0;
                    if (z_pos != line_str.npos && z_pos + 2 < line_str.size()) {
                        // Try to parse the numeric value.
                        std::string z_sub = line_str.substr(z_pos + 2);
                        char       *c     = &z_sub[0];
                        char       *end   = c + sizeof(z_sub.c_str());

                        auto is_end_of_word = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0 || c == ';'; };

                        auto [pend, ec] = fast_float::from_chars(c, end, temp_z);
                        if (pend != c && is_end_of_word(*pend)) {
                            // The axis value has been parsed correctly.
                            x            = temp_z;
                            is_z_changed = true;
                        }
                    }
                }

                {
                    float &y      = pos.y();
                    auto   z_pos  = line_str.find(" Y");
                    float  temp_z = 0;
                    if (z_pos != line_str.npos && z_pos + 2 < line_str.size()) {
                        // Try to parse the numeric value.
                        std::string z_sub = line_str.substr(z_pos + 2);
                        char       *c     = &z_sub[0];
                        char       *end   = c + sizeof(z_sub.c_str());

                        auto is_end_of_word = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0 || c == ';'; };

                        auto [pend, ec] = fast_float::from_chars(c, end, temp_z);
                        if (pend != c && is_end_of_word(*pend)) {
                            // The axis value has been parsed correctly.
                            y            = temp_z;
                            is_z_changed = true;
                        }
                    }
                }

                {
                    float &z      = pos.z();
                    auto   z_pos  = line_str.find(" Z");
                    float  temp_z = 0;
                    if (z_pos != line_str.npos && z_pos + 2 < line_str.size()) {
                        // Try to parse the numeric value.
                        std::string z_sub = line_str.substr(z_pos + 2);
                        char       *c     = &z_sub[0];
                        char       *end   = c + sizeof(z_sub.c_str());

                        auto is_end_of_word = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0 || c == ';'; };

                        auto [pend, ec] = fast_float::from_chars(c, end, temp_z);
                        if (pend != c && is_end_of_word(*pend)) {
                            // The axis value has been parsed correctly.
                            z            = temp_z;
                            is_z_changed = true;
                        }
                    }
                }
            }
        }
        // loop to handle next line
        start_index = end_index + 1;
        end_index   = start_index;
    }
    return is_z_changed;
}

void GCodeProcessor::process_tags(const std::string_view comment, bool producers_enabled)
{
    // producers tags
    if (producers_enabled && process_producers_tags(comment))
        return;

    // extrusion role tag
    if (boost::starts_with(comment, machine_tag(ETags::Role))) {
        set_extrusion_role(ExtrusionEntity::string_to_role(comment.substr(machine_tag(ETags::Role).length())));
        // A measured role entered without a fresh reading must not inherit the model printed before
        // a support or another unmeasured section.
        if (!measures_overhang(m_extrusion_role))
            m_overhang_percentage = 0.0f;
        if (m_extrusion_role == erExternalPerimeter)
            m_seams_detector.activate(true);
        m_processing_start_custom_gcode = (m_extrusion_role == erCustom && m_g1_line_id == 0);
        return;
    }

    // ; OBJECT_ID  start
    // Every printer labels its objects as "; printing object <name> id:<n> copy <m>"; a Bambu
    // printer follows it with "; start printing object, unique label id: <n>", whose id is the
    // instance's and wins. The stop line reads " stop printing object" in both styles.
    if (boost::starts_with(comment, " start printing object") || boost::starts_with(comment, " printing object")) {
        m_object_label_id = get_object_label_id(comment);
        return;
    }

    // ; OBJECT_ID  end
    if (boost::starts_with(comment, " stop printing object")) {
        m_object_label_id = -1;
        return;
    }

    // ; Z_HEIGHT:
    if (boost::starts_with(comment, " Z_HEIGHT:")) {
        m_print_z = get_z_height(comment);
        store_layer_z(m_print_z);
        return;
    }

    // ;Z: -- the layer Z tag non-BBL printers write. MoveVertex::print_z stays unset
    // for them, as the check of the printable height reads it.
    if (boost::starts_with(comment, "Z:")) {
        store_layer_z(get_z_height(comment));
        return;
    }

    if (boost::starts_with(comment, " CONFIG_BLOCK_START")) {
        m_in_config_block = true;
        return;
    }
    if (boost::starts_with(comment, " CONFIG_BLOCK_END")) {
        m_in_config_block = false;
        return;
    }

    // Belt printer: derive the physical tilt magnitude from the slicing-rotation
    // angle header comment (used to enable the preview's belt view). Only the belt
    // header carries it outside the config block; the config block lists the key
    // for every printer, belt or not.
    if (!m_in_config_block && boost::starts_with(comment, " belt_slice_rotation_angle = ")) {
        try {
            m_result.belt_tilt_angle = std::abs(std::stof(std::string(comment.substr(29))));
        } catch (...) {}
        return;
    }
    // wipe start tag
    if (boost::starts_with(comment, machine_tag(ETags::Wipe_Start))) {
        m_wiping = true;
        return;
    }

    // wipe end tag
    if (boost::starts_with(comment, machine_tag(ETags::Wipe_End))) {
        m_wiping = false;
        return;
    }

    if (boost::starts_with(comment, machine_tag(ETags::Wipe_Tower_Start))) {
        m_wipe_tower = true;
        return;
    }

    if (boost::starts_with(comment, machine_tag(ETags::Wipe_Tower_End))) {
        m_wipe_tower = false;
        m_used_filaments.process_wipe_tower_cache(this);
        return;
    }

    // SKIPPABLE region tags. Mark the current section so its time blocks are stamped with the skip
    // type. The shipping time_lapse_gcode template emits these tags fleet-wide, so this parse fires on
    // essentially every slice (m_skippable → true, m_skippable_type → stTimelapse); it only sets
    // internal state and early-returns, so the output is byte-identical until the injector reads the
    // stamps.
    if (boost::starts_with(comment, GCodeProcessor::Skippable_Start_Tag)) {
        m_skippable = true;
        return;
    }

    if (boost::starts_with(comment, GCodeProcessor::Skippable_End_Tag)) {
        m_skippable = false;
        m_skippable_type = SkipType::stNone;
        return;
    }

    // skippable type
    if (boost::starts_with(comment, GCodeProcessor::Skippable_Type_Tag)) {
        std::string_view type = comment.substr(GCodeProcessor::Skippable_Type_Tag.length());
        set_skippable_type(type);
        return;
    }

    //BBS: flush start tag
    if (boost::starts_with(comment, GCodeProcessor::Flush_Start_Tag)) {
        m_flushing = true;
        return;
    }

    //BBS: flush end tag
    if (boost::starts_with(comment, GCodeProcessor::Flush_End_Tag)) {
        m_flushing = false;
        return;
    }

    if (boost::starts_with(comment, GCodeProcessor::VFlush_Start_Tag)) {
        m_virtual_flushing = true;
        return;
    }

    if (boost::starts_with(comment, GCodeProcessor::VFlush_End_Tag)) {
        m_virtual_flushing = false;
        return;
    }

    // End gcode marker: skip post-print M400 S/P dwells after this point so the M73 estimate reports
    // print-completion time, not post-print filtration/cooldown. BBS drops the same remainder in
    // calculate_time(is_final).
    if (comment == Machine_End_GCode_Start_Tag) {
        m_skip_end_gcode_delays = true;
        return;
    }

    // Orca: Integrate filament consumption for purging performed to an external device and controlled via macros
    // (eg. Happy Hare) in the filament consumption stats.
    if (boost::starts_with(comment, GCodeProcessor::External_Purge_Tag)) {
        static const std::regex numberRegex(R"(\d+\.\d+)");
        std::smatch match;
        std::string line(comment);
        if (std::regex_search(line, match, numberRegex)) {
            int filament_id = get_filament_id();
            float filament_diameter = (static_cast<size_t>(filament_id) < m_result.filament_diameters.size()) ?  m_result.filament_diameters[filament_id] : m_result.filament_diameters.back();
            float filament_radius = 0.5f * filament_diameter;
            float area_filament_cross_section = static_cast<float>(M_PI) * sqr(filament_radius);

            float dE = std::stof(match.str());
            float volume_extruded_filament = area_filament_cross_section * dE;
            m_used_filaments.update_flush_per_filament(filament_id, volume_extruded_filament);
        }
        return;
    }

    if (!producers_enabled || m_producer == EProducer::OrcaSlicer) {
        // height tag
        if (boost::starts_with(comment, machine_tag(ETags::Height))) {
            if (!parse_number(comment.substr(machine_tag(ETags::Height).size()), m_forced_height))
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Height (" << comment << ").";
            return;
        }
        // width tag
        if (boost::starts_with(comment, machine_tag(ETags::Width))) {
            if (!parse_number(comment.substr(machine_tag(ETags::Width).size()), m_forced_width))
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Width (" << comment << ").";
            return;
        }
        // Orca: Accept only finite, nonnegative spacing. Invalid tags clear a stale override, and this
        // auxiliary tag alone must not advertise overhang data when no percentages were provided.
        if (boost::starts_with(comment, machine_tag(ETags::Overhang_Z_Distance))) {
            float z_distance = 0.0f;
            if (!parse_overhang_number(comment.substr(machine_tag(ETags::Overhang_Z_Distance).size()), z_distance) ||
                !std::isfinite(z_distance) || z_distance < 0.0f) {
                m_overhang_z_distance = 0.0f;
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid Overhang Z distance (" << comment << ").";
                return;
            }
            m_overhang_z_distance = z_distance;
            return;
        }
        // Orca: Validate a temporary value before publishing it: parsing can partially succeed, and
        // clamping alone does not reject NaN. Clear invalid readings so they cannot poison preview colors.
        if (boost::starts_with(comment, machine_tag(ETags::Overhang))) {
            // Orca: A new scalar reading supersedes any pending profile from preceding metadata,
            // and starts a new line: the pieces of a split line carry no metadata between them.
            m_overhang_profile.clear();
            m_overhang_profile_samples = 0;
            m_open_overhang_line_profile = 0;
            float percentage = 0.0f;
            if (!parse_overhang_number(comment.substr(machine_tag(ETags::Overhang).size()), percentage) ||
                !std::isfinite(percentage)) {
                m_overhang_percentage = 0.0f;
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Overhang (" << comment << ").";
                return;
            }
            m_overhang_percentage = std::clamp(percentage, 0.0f, MAX_OVERHANG_PERCENTAGE);
            m_result.has_overhang_metadata = true;
            return;
        }
        // Uniform profiles arrive as total,offset,percentages... in ordered chunks, a run of equal cells as
        // value*count. Validate complete numbers, bounds and ordering before allowing a profile into the preview.
        const bool arc_profile = boost::starts_with(comment, machine_tag(ETags::Overhang_Arc));
        if (arc_profile || boost::starts_with(comment, machine_tag(ETags::Overhang_Line))) {
            const ETags type = arc_profile ? ETags::Overhang_Arc : ETags::Overhang_Line;
            m_open_overhang_line_profile = 0;
            std::string_view data = comment.substr(machine_tag(type).size());
            const auto next_token = [&data]() {
                const size_t comma = data.find(',');
                const std::string_view token = data.substr(0, comma);
                data = comma == std::string_view::npos ? std::string_view{} : data.substr(comma + 1);
                return token;
            };
            // Orca: The legacy numeric parser supports int, not size_t. Keep the bounded header portable
            // and reject missing fields before calling converters that require a nonempty string.
            int total = 0;
            int offset = 0;
            bool valid = !data.empty() && data.back() != ',' && parse_overhang_number(next_token(), total) &&
                !data.empty() && parse_overhang_number(next_token(), offset) && !data.empty() &&
                total >= 2 && total <= MAX_OVERHANG_PROFILE_SAMPLES && offset >= 0;
            if (valid && offset == 0) {
                m_overhang_profile.clear();
                m_overhang_profile_samples = total;
                m_overhang_profile_type = type;
            }
            valid = valid && type == m_overhang_profile_type &&
                total == m_overhang_profile_samples && offset == GCodeProcessorResult::overhang_cells(m_overhang_profile);
            while (valid && !data.empty()) {
                const std::string_view token = next_token();
                const size_t star = token.find('*');
                float percentage = 0.0f;
                int count = 1;
                const size_t cells = GCodeProcessorResult::overhang_cells(m_overhang_profile);
                valid = parse_overhang_number(token.substr(0, star), percentage) && std::isfinite(percentage) &&
                    percentage >= 0.0f && percentage <= MAX_OVERHANG_PERCENTAGE &&
                    (star == std::string_view::npos ||
                        (parse_overhang_number(token.substr(star + 1), count) && count >= 2)) &&
                    cells + size_t(count) <= size_t(total);
                // Keep runs, whether the G-code wrote equal cells as value*count or one by one.
                if (valid && !m_overhang_profile.empty() && m_overhang_profile.back().percentage == percentage)
                    m_overhang_profile.back().end_cell = uint32_t(cells + count);
                else if (valid)
                    m_overhang_profile.push_back({uint32_t(cells + count), percentage});
            }
            if (!valid) {
                m_overhang_profile.clear();
                m_overhang_profile_samples = 0;
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid overhang profile (" << comment << ").";
            }
            return;
        }
        // Orca: manual tool change tag
        if (m_manual_filament_change && boost::starts_with(comment, machine_tag(ETags::Manual_Tool_Change))) {
            std::string_view tool_change_cmd = comment.substr(machine_tag(ETags::Manual_Tool_Change).length());
            if (boost::starts_with(tool_change_cmd, "T")) {
                process_T(tool_change_cmd);
            }
        }
    }

    // color change tag
    if (boost::starts_with(comment, machine_tag(ETags::Color_Change))) {
        unsigned char filament_id = 0;
        static std::vector<std::string> Default_Colors = {
            "#0B2C7A", // { 0.043f, 0.173f, 0.478f }, // bluish
            "#1C8891", // { 0.110f, 0.533f, 0.569f },
            "#AAF200", // { 0.667f, 0.949f, 0.000f },
            "#F5CE0A", // { 0.961f, 0.808f, 0.039f },
            "#D16830", // { 0.820f, 0.408f, 0.188f },
            "#942616", // { 0.581f, 0.149f, 0.087f }  // reddish
        };

        std::string color = Default_Colors[0];
        auto is_valid_color = [](const std::string& color) {
            auto is_hex_digit = [](char c) {
                return ((c >= '0' && c <= '9') ||
                        (c >= 'A' && c <= 'F') ||
                        (c >= 'a' && c <= 'f'));
            };

            if (color[0] != '#' || color.length() != 7)
                return false;
            for (int i = 1; i <= 6; ++i) {
                if (!is_hex_digit(color[i]))
                    return false;
            }
            return true;
        };

        std::vector<std::string> tokens;
        boost::split(tokens, comment, boost::is_any_of(","), boost::token_compress_on);
        if (tokens.size() > 1) {
            if (tokens[1][0] == 'T') {
                int eid;
                if (!parse_number(tokens[1].substr(1), eid) || eid < 0 || eid > 255) {
                    BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Color_Change (" << comment << ").";
                    return;
                }
                filament_id = static_cast<unsigned char>(eid);
            }
        }
        if (tokens.size() > 2) {
            if (is_valid_color(tokens[2]))
                color = tokens[2];
        }
        else {
            color = Default_Colors[m_last_default_color_id];
            ++m_last_default_color_id;
            if (m_last_default_color_id == Default_Colors.size())
                m_last_default_color_id = 0;
        }

        if (filament_id < m_extruder_colors.size())
            m_extruder_colors[filament_id] = static_cast<unsigned char>(m_extruder_offsets.size()) + m_cp_color.counter; // color_change position in list of color for preview
        ++m_cp_color.counter;
        if (m_cp_color.counter == UCHAR_MAX)
            m_cp_color.counter = 0;

        if (get_filament_id() == filament_id) {
            m_cp_color.current = m_extruder_colors[filament_id];
            store_move_vertex(EMoveType::Color_change);
            CustomGCode::Item item = { static_cast<double>(m_end_position[2]), CustomGCode::ColorChange, filament_id + 1, color, "" };
            m_result.custom_gcode_per_print_z.emplace_back(item);
            m_options_z_corrector.set();
            process_custom_gcode_time(CustomGCode::ColorChange);
            process_filaments(CustomGCode::ColorChange);
        }

        return;
    }

    // pause print tag
    if (comment == machine_tag(ETags::Pause_Print)) {
        store_move_vertex(EMoveType::Pause_Print);
        CustomGCode::Item item = { static_cast<double>(m_end_position[2]), CustomGCode::PausePrint, get_filament_id() + 1, "", ""};
        m_result.custom_gcode_per_print_z.emplace_back(item);
        m_options_z_corrector.set();
        process_custom_gcode_time(CustomGCode::PausePrint);
        return;
    }

    // custom code tag
    if (comment == machine_tag(ETags::Custom_Code)) {
        store_move_vertex(EMoveType::Custom_GCode);
        CustomGCode::Item item = { static_cast<double>(m_end_position[2]), CustomGCode::Custom, get_filament_id() + 1, "", ""};
        m_result.custom_gcode_per_print_z.emplace_back(item);
        m_options_z_corrector.set();
        return;
    }

    // Orca: the next printing move starts an outer wall, whatever its role
    if (comment == machine_tag(ETags::Outer_Overhang_Wall)) {
        m_outer_overhang_pending = true;
        return;
    }

    // layer change tag
    if (comment == machine_tag(ETags::Layer_Change)) {
        ++m_layer_id;
        return;
    }
}

bool GCodeProcessor::process_producers_tags(const std::string_view comment)
{
    switch (m_producer)
    {
    case EProducer::Slic3rPE:
    case EProducer::Slic3r:
    case EProducer::SuperSlicer:
    case EProducer::OrcaSlicer: { return process_bambuslicer_tags(comment); }
    case EProducer::Cura:        { return process_cura_tags(comment); }
    case EProducer::Simplify3D:  { return process_simplify3d_tags(comment); }
    case EProducer::CraftWare:   { return process_craftware_tags(comment); }
    case EProducer::ideaMaker:   { return process_ideamaker_tags(comment); }
    case EProducer::KissSlicer:  { return process_kissslicer_tags(comment); }
    default:                     { return false; }
    }
}

bool GCodeProcessor::process_bambuslicer_tags(const std::string_view comment)
{
    return false;
}

bool GCodeProcessor::process_cura_tags(const std::string_view comment)
{
    // TYPE -> extrusion role
    std::string tag = "TYPE:";
    size_t pos = comment.find(tag);
    if (pos != comment.npos) {
        const std::string_view type = comment.substr(pos + tag.length());
        if (type == "SKIRT")
            set_extrusion_role(erSkirt);
        else if (type == "WALL-OUTER")
            set_extrusion_role(erExternalPerimeter);
        else if (type == "WALL-INNER")
            set_extrusion_role(erPerimeter);
        else if (type == "SKIN")
            set_extrusion_role(erSolidInfill);
        else if (type == "FILL")
            set_extrusion_role(erInternalInfill);
        else if (type == "SUPPORT")
            set_extrusion_role(erSupportMaterial);
        else if (type == "SUPPORT-INTERFACE")
            set_extrusion_role(erSupportMaterialInterface);
        else if (type == "PRIME-TOWER")
            set_extrusion_role(erWipeTower);
        else {
            set_extrusion_role(erNone);
            BOOST_LOG_TRIVIAL(warning) << "GCodeProcessor found unknown extrusion role: " << type;
        }

        if (m_extrusion_role == erExternalPerimeter)
            m_seams_detector.activate(true);

        return true;
    }

    // flavor
    tag = "FLAVOR:";
    pos = comment.find(tag);
    if (pos != comment.npos) {
        const std::string_view flavor = comment.substr(pos + tag.length());
        if (flavor == "BFB")
            m_flavor = gcfMarlinLegacy; // is this correct ?
        else if (flavor == "Mach3")
            m_flavor = gcfMach3;
        else if (flavor == "Makerbot")
            m_flavor = gcfMakerWare;
        else if (flavor == "UltiGCode")
            m_flavor = gcfMarlinLegacy; // is this correct ?
        else if (flavor == "Marlin(Volumetric)")
            m_flavor = gcfMarlinLegacy; // is this correct ?
        else if (flavor == "Griffin")
            m_flavor = gcfMarlinLegacy; // is this correct ?
        else if (flavor == "Repetier")
            m_flavor = gcfRepetier;
        else if (flavor == "RepRap")
            m_flavor = gcfRepRapFirmware;
        else if (flavor == "Marlin")
            m_flavor = gcfMarlinLegacy;
        else
            BOOST_LOG_TRIVIAL(warning) << "GCodeProcessor found unknown flavor: " << flavor;

        return true;
    }

    // layer
    tag = "LAYER:";
    pos = comment.find(tag);
    if (pos != comment.npos) {
        ++m_layer_id;
        return true;
    }

    return false;
}

bool GCodeProcessor::process_simplify3d_tags(const std::string_view comment)
{
    // extrusion roles

    // in older versions the comments did not contain the key 'feature'
    std::string_view cmt = comment;
    size_t pos = cmt.find(" feature");
    if (pos == 0)
        cmt.remove_prefix(8);

    // ; skirt
    pos = cmt.find(" skirt");
    if (pos == 0) {
        set_extrusion_role(erSkirt);
        return true;
    }

    // ; outer perimeter
    pos = cmt.find(" outer perimeter");
    if (pos == 0) {
        set_extrusion_role(erExternalPerimeter);
        m_seams_detector.activate(true);
        return true;
    }

    // ; inner perimeter
    pos = cmt.find(" inner perimeter");
    if (pos == 0) {
        set_extrusion_role(erPerimeter);
        return true;
    }

    // ; gap fill
    pos = cmt.find(" gap fill");
    if (pos == 0) {
        set_extrusion_role(erGapFill);
        return true;
    }

    // ; infill
    pos = cmt.find(" infill");
    if (pos == 0) {
        set_extrusion_role(erInternalInfill);
        return true;
    }

    // ; solid layer
    pos = cmt.find(" solid layer");
    if (pos == 0) {
        set_extrusion_role(erSolidInfill);
        return true;
    }

    // ; bridge
    pos = cmt.find(" bridge");
    if (pos == 0) {
        set_extrusion_role(erBridgeInfill);
        return true;
    }

    // ; internal bridge
    pos = cmt.find(" internal bridge");
    if (pos == 0) {
        set_extrusion_role(erInternalBridgeInfill);
        return true;
    }

    // ; support
    pos = cmt.find(" support");
    if (pos == 0) {
        set_extrusion_role(erSupportMaterial);
        return true;
    }

    // ; dense support
    pos = cmt.find(" dense support");
    if (pos == 0) {
        set_extrusion_role(erSupportMaterialInterface);
        return true;
    }

    // ; prime pillar
    pos = cmt.find(" prime pillar");
    if (pos == 0) {
        set_extrusion_role(erWipeTower);
        return true;
    }

    // ; ooze shield
    pos = cmt.find(" ooze shield");
    if (pos == 0) {
        set_extrusion_role(erNone); // Missing mapping
        return true;
    }

    // ; raft
    pos = cmt.find(" raft");
    if (pos == 0) {
        set_extrusion_role(erSupportMaterial);
        return true;
    }

    // ; internal single extrusion
    pos = cmt.find(" internal single extrusion");
    if (pos == 0) {
        set_extrusion_role(erNone); // Missing mapping
        return true;
    }

    // geometry
    // ; tool
    std::string tag = " tool";
    pos = cmt.find(tag);
    if (pos == 0) {
        const std::string_view data = cmt.substr(pos + tag.length());
        std::string h_tag = "H";
        size_t h_start = data.find(h_tag);
        size_t h_end = data.find_first_of(' ', h_start);
        std::string w_tag = "W";
        size_t w_start = data.find(w_tag);
        size_t w_end = data.find_first_of(' ', w_start);
        if (h_start != data.npos) {
            if (!parse_number(data.substr(h_start + 1, (h_end != data.npos) ? h_end - h_start - 1 : h_end), m_forced_height))
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Height (" << comment << ").";
        }
        if (w_start != data.npos) {
            if (!parse_number(data.substr(w_start + 1, (w_end != data.npos) ? w_end - w_start - 1 : w_end), m_forced_width))
                BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Width (" << comment << ").";
        }

        return true;
    }

    // ; layer
    tag = " layer";
    pos = cmt.find(tag);
    if (pos == 0) {
        // skip lines "; layer end"
        const std::string_view data = cmt.substr(pos + tag.length());
        size_t end_start = data.find("end");
        if (end_start == data.npos)
            ++m_layer_id;

        return true;
    }

    return false;
}

bool GCodeProcessor::process_craftware_tags(const std::string_view comment)
{
    // segType -> extrusion role
    std::string tag = "segType:";
    size_t pos = comment.find(tag);
    if (pos != comment.npos) {
        const std::string_view type = comment.substr(pos + tag.length());
        if (type == "Skirt")
            set_extrusion_role(erSkirt);
        else if (type == "Perimeter")
            set_extrusion_role(erExternalPerimeter);
        else if (type == "HShell")
            set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        else if (type == "InnerHair")
            set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        else if (type == "Loop")
            set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        else if (type == "Infill")
            set_extrusion_role(erInternalInfill);
        else if (type == "Raft")
            set_extrusion_role(erSkirt);
        else if (type == "Support")
            set_extrusion_role(erSupportMaterial);
        else if (type == "SupportTouch")
            set_extrusion_role(erSupportMaterial);
        else if (type == "SoftSupport")
            set_extrusion_role(erSupportMaterialInterface);
        else if (type == "Pillar")
            set_extrusion_role(erWipeTower);
        else {
            set_extrusion_role(erNone);
            BOOST_LOG_TRIVIAL(warning) << "GCodeProcessor found unknown extrusion role: " << type;
        }

        if (m_extrusion_role == erExternalPerimeter)
            m_seams_detector.activate(true);

        return true;
    }

    // layer
    pos = comment.find(" Layer #");
    if (pos == 0) {
        ++m_layer_id;
        return true;
    }

    return false;
}

bool GCodeProcessor::process_ideamaker_tags(const std::string_view comment)
{
    // TYPE -> extrusion role
    std::string tag = "TYPE:";
    size_t pos = comment.find(tag);
    if (pos != comment.npos) {
        const std::string_view type = comment.substr(pos + tag.length());
        if (type == "RAFT")
            set_extrusion_role(erSkirt);
        else if (type == "WALL-OUTER")
            set_extrusion_role(erExternalPerimeter);
        else if (type == "WALL-INNER")
            set_extrusion_role(erPerimeter);
        else if (type == "SOLID-FILL")
            set_extrusion_role(erSolidInfill);
        else if (type == "FILL")
            set_extrusion_role(erInternalInfill);
        else if (type == "BRIDGE")
            set_extrusion_role(erBridgeInfill);
        else if (type == "INTERNAL BRIDGE")
            set_extrusion_role(erInternalBridgeInfill);
        else if (type == "SUPPORT")
            set_extrusion_role(erSupportMaterial);
        else {
            set_extrusion_role(erNone);
            BOOST_LOG_TRIVIAL(warning) << "GCodeProcessor found unknown extrusion role: " << type;
        }

        if (m_extrusion_role == erExternalPerimeter)
            m_seams_detector.activate(true);

        return true;
    }

    // geometry
    // width
    tag = "WIDTH:";
    pos = comment.find(tag);
    if (pos != comment.npos) {
        if (!parse_number(comment.substr(pos + tag.length()), m_forced_width))
            BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Width (" << comment << ").";
        return true;
    }

    // height
    tag = "HEIGHT:";
    pos = comment.find(tag);
    if (pos != comment.npos) {
        if (!parse_number(comment.substr(pos + tag.length()), m_forced_height))
            BOOST_LOG_TRIVIAL(error) << "GCodeProcessor encountered an invalid value for Height (" << comment << ").";
        return true;
    }

    // layer
    pos = comment.find("LAYER:");
    if (pos == 0) {
        ++m_layer_id;
        return true;
    }

    return false;
}

bool GCodeProcessor::process_kissslicer_tags(const std::string_view comment)
{
    // extrusion roles

    // ; 'Raft Path'
    size_t pos = comment.find(" 'Raft Path'");
    if (pos == 0) {
        set_extrusion_role(erSkirt);
        return true;
    }

    // ; 'Support Interface Path'
    pos = comment.find(" 'Support Interface Path'");
    if (pos == 0) {
        set_extrusion_role(erSupportMaterialInterface);
        return true;
    }

    // ; 'Travel/Ironing Path'
    pos = comment.find(" 'Travel/Ironing Path'");
    if (pos == 0) {
        set_extrusion_role(erIroning);
        return true;
    }

    // ; 'Support (may Stack) Path'
    pos = comment.find(" 'Support (may Stack) Path'");
    if (pos == 0) {
        set_extrusion_role(erSupportMaterial);
        return true;
    }

    // ; 'Perimeter Path'
    pos = comment.find(" 'Perimeter Path'");
    if (pos == 0) {
        set_extrusion_role(erExternalPerimeter);
        m_seams_detector.activate(true);
        return true;
    }

    // ; 'Pillar Path'
    pos = comment.find(" 'Pillar Path'");
    if (pos == 0) {
        set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        return true;
    }

    // ; 'Destring/Wipe/Jump Path'
    pos = comment.find(" 'Destring/Wipe/Jump Path'");
    if (pos == 0) {
        set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        return true;
    }

    // ; 'Prime Pillar Path'
    pos = comment.find(" 'Prime Pillar Path'");
    if (pos == 0) {
        set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        return true;
    }

    // ; 'Loop Path'
    pos = comment.find(" 'Loop Path'");
    if (pos == 0) {
        set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        return true;
    }

    // ; 'Crown Path'
    pos = comment.find(" 'Crown Path'");
    if (pos == 0) {
        set_extrusion_role(erNone); // <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<
        return true;
    }

    // ; 'Solid Path'
    pos = comment.find(" 'Solid Path'");
    if (pos == 0) {
        set_extrusion_role(erNone);
        return true;
    }

    // ; 'Stacked Sparse Infill Path'
    pos = comment.find(" 'Stacked Sparse Infill Path'");
    if (pos == 0) {
        set_extrusion_role(erInternalInfill);
        return true;
    }

    // ; 'Sparse Infill Path'
    pos = comment.find(" 'Sparse Infill Path'");
    if (pos == 0) {
        set_extrusion_role(erSolidInfill);
        return true;
    }

    // geometry

    // layer
    pos = comment.find(" BEGIN_LAYER_");
    if (pos == 0) {
        ++m_layer_id;
        return true;
    }

    return false;
}

bool GCodeProcessor::detect_producer(const std::string_view comment)
{
    for (const auto& [id, search_string] : Producers) {
        size_t pos = comment.find(search_string);
        if (pos != comment.npos) {
            m_producer = id;
            //BOOST_LOG_TRIVIAL(info) << "Detected gcode producer: " << search_string;
            return true;
        }
    }
    return false;
}

void GCodeProcessor::process_G0(const GCodeReader::GCodeLine& line)
{
    process_G1(line);
}

void GCodeProcessor::update_position_known_from_move(
    const std::array<std::optional<double>, 4> &axes,
    const G1DiscretizationOrigin origin)
{
    if (origin != G1DiscretizationOrigin::G1 || m_global_positioning_type != EPositioningType::Absolute)
        return;

    for (unsigned char axis = X; axis <= Z; ++axis) {
        if (axes[axis].has_value())
            m_axis_position_known[axis] = m_axis_origin_known[axis];
    }
}

void GCodeProcessor::update_position_known_from_move(const GCodeReader::GCodeLine &line)
{
    if (m_global_positioning_type != EPositioningType::Absolute)
        return;

    for (unsigned char axis = X; axis <= Z; ++axis) {
        if (line.has(static_cast<Axis>(axis)))
            m_axis_position_known[axis] = m_axis_origin_known[axis];
    }
}

void GCodeProcessor::process_G1(const GCodeReader::GCodeLine& line, const std::optional<unsigned int>& remaining_internal_g1_lines)
{
    const bool new_profile = m_overhang_profile_samples != 0;
    GCodeProcessorResult::OverhangRuns profile = take_overhang_profile(line, ETags::Overhang_Line);
    Vec3f start = Vec3f::Zero();
    if (!profile.empty() && !m_result.moves.empty())
        start = m_result.moves.back().position;
    std::array<std::optional<double>, 4> g1_axes = { std::nullopt, std::nullopt, std::nullopt, std::nullopt };
    if (line.has_x()) g1_axes[X] = (double)line.x();
    if (line.has_y()) g1_axes[Y] = (double)line.y();
    if (line.has_z()) g1_axes[Z] = (double)line.z();
    if (line.has_e()) g1_axes[E] = (double)line.e();
    std::optional<double> g1_feedrate = std::nullopt;
    if (line.has_f()) g1_feedrate = (double)line.f();
    if (m_flavor == gcfKlipper) {
        // Preserve decimal coordinates for short segments without parsing twice.
        for (unsigned char axis = X; axis <= E; ++axis)
            if (line.has(static_cast<Axis>(axis)))
                g1_axes[axis] = line.precise_value(static_cast<Axis>(axis));
        if (line.has_f())
            g1_feedrate = line.precise_value(F);
    }
    process_G1(g1_axes, g1_feedrate);
    if (!new_profile && m_open_overhang_line_profile == 0)
        return;
    // Feedrate-only G1 commands may sit between the pieces of a split line.
    if (!new_profile && !line.has_x() && !line.has_y() && !line.has_z() && !line.has_e())
        return;
    // A piece in a role the metadata does not measure ends the split line instead of extending it.
    GCodeProcessorResult::MoveVertex *move = !m_result.moves.empty() && line.cmd() == "G1" && m_result.moves.back().gcode_id == m_line_id &&
        m_result.moves.back().type == EMoveType::Extrude && measures_overhang(m_extrusion_role) ? &m_result.moves.back() : nullptr;
    const unsigned int open_profile = std::exchange(m_open_overhang_line_profile, 0);
    if (move == nullptr)
        return;
    // The planner processes the original G1 once. Only the renderer will subdivide its profile,
    // including any actual-speed vertices inserted later by the time processor.
    if (!profile.empty()) {
        m_result.overhang_line_profiles.push_back({start, move->position, std::move(profile)});
        move->overhang_profile_id = m_open_overhang_line_profile = static_cast<unsigned int>(m_result.overhang_line_profiles.size());
        m_result.has_overhang_metadata = true;
        return;
    }
    // The pressure equalizer and the fan mover split a G1 after the profile was written, keeping its marker on
    // every piece. Extend the profile over the collinear pieces that follow, so each renders its own cells.
    if (new_profile || open_profile == 0 || !has_inline_tag(line.comment(), ETags::Overhang_Line_Apply))
        return;
    GCodeProcessorResult::OverhangLineProfile &open = m_result.overhang_line_profiles[open_profile - 1];
    const Vec3f chain = move->position - open.start;
    const Vec3f covered = open.end - open.start;
    const float chain_length_squared = chain.squaredNorm();
    // Positions carry three decimals, so the previous end may sit a few microns off the extended line.
    if (chain_length_squared <= covered.squaredNorm() || covered.dot(chain) <= 0.0f ||
        (covered - chain * (covered.dot(chain) / chain_length_squared)).norm() > 0.01f)
        return;
    open.end = move->position;
    move->overhang_profile_id = m_open_overhang_line_profile = open_profile;
}

void GCodeProcessor::process_G1(const std::array<std::optional<double>, 4>& axes, const std::optional<double>& feedrate,
    G1DiscretizationOrigin origin, const std::optional<unsigned int>& remaining_internal_g1_lines)
{
    const std::array<bool, 3> start_axis_known = m_axis_position_known;
    int filament_id = get_filament_id();
    int last_filament_id = get_last_filament_id();
    float filament_diameter = (static_cast<size_t>(filament_id) < m_result.filament_diameters.size()) ? m_result.filament_diameters[filament_id] : m_result.filament_diameters.back();
    float filament_radius = 0.5f * filament_diameter;
    float area_filament_cross_section = static_cast<float>(M_PI) * sqr(filament_radius);

    auto move_type = [this](const AxisCoords& delta_pos) {
        if (m_wiping)
            return EMoveType::Wipe;
        else if (delta_pos[E] < 0.0f)
            return (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f || delta_pos[Z] != 0.0f) ? EMoveType::Travel : EMoveType::Retract;
        else if (delta_pos[E] > 0.0f) {
            if (delta_pos[X] == 0.0f && delta_pos[Y] == 0.0f)
                return (delta_pos[Z] == 0.0f) ? EMoveType::Unretract : EMoveType::Travel;
            else if (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f)
                return EMoveType::Extrude;
        }
        else if (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f || delta_pos[Z] != 0.0f)
            return EMoveType::Travel;

        return EMoveType::Noop;
    };

    auto extract_absolute_position_on_axis = [&](Axis axis, std::optional<double> value, double area_filament_cross_section)
    {
        if (value.has_value()) {
            bool is_relative = (m_global_positioning_type == EPositioningType::Relative);
            if (axis == E)
                is_relative |= (m_e_local_positioning_type == EPositioningType::Relative);

            const double lengthsScaleFactor = (m_units == EUnits::Inches) ? double(INCHES_TO_MM) : 1.0;
            double       ret                = *value * lengthsScaleFactor;
            // if (axis == E && m_use_volumetric_e)
            //     ret /= area_filament_cross_section;
            return is_relative ? m_start_position[axis] + ret : m_origin[axis] + ret;
        }
        else
            return m_start_position[axis];
    };

    ++m_g1_line_id;

    // enable processing of lines M201/M203/M204/M205
    m_time_processor.machine_envelope_processing_enabled = true;

    // updates axes positions from line
    for (unsigned char a = X; a <= E; ++a) {
        m_end_position[a] = extract_absolute_position_on_axis((Axis)a, axes[a], double(area_filament_cross_section));
    }
    update_position_known_from_move(axes, origin);

    // updates feedrate from line, if present
    if (feedrate.has_value())
        m_feedrate = (*feedrate) * MMMIN_TO_MMSEC;

    // calculates movement deltas
    float max_abs_delta = 0.0f;
    AxisCoords delta_pos;
    for (unsigned char a = X; a <= E; ++a) {
        delta_pos[a] = m_end_position[a] - m_start_position[a];
        max_abs_delta = std::max<float>(max_abs_delta, std::abs(delta_pos[a]));
    }

    // no displacement, return
    if (max_abs_delta == 0.0f)
        return;

    EMoveType type = move_type(delta_pos);
    const float delta_xyz = std::sqrt(sqr(delta_pos[X]) + sqr(delta_pos[Y]) + sqr(delta_pos[Z]));
    m_travel_dist = delta_xyz;

    if (!m_processing_homing_move && m_exclusion_volume_path_checker.configured()) {
        std::optional<ExclusionVolumeMotionType> exclusion_motion_type;
        switch (type) {
        case EMoveType::Travel:
            exclusion_motion_type = ExclusionVolumeMotionType::Travel;
            break;
        case EMoveType::Extrude:
        case EMoveType::Wipe:
            exclusion_motion_type = ExclusionVolumeMotionType::Extrude;
            break;
        case EMoveType::Retract:
        case EMoveType::Unretract:
            exclusion_motion_type = ExclusionVolumeMotionType::Other;
            break;
        default:
            break;
        }

        if (exclusion_motion_type) {
            m_exclusion_volume_path_checker.check_motion(
                Vec3d(m_start_position[X], m_start_position[Y], m_start_position[Z]),
                Vec3d(m_end_position[X], m_end_position[Y], m_end_position[Z]),
                start_axis_known[X] && start_axis_known[Y],
                m_axis_position_known[X] && m_axis_position_known[Y],
                start_axis_known[Z],
                m_axis_position_known[Z],
                get_extruder_id(false),
                *exclusion_motion_type,
                static_cast<unsigned char>(type),
                m_line_id,
                m_result.moves.size());
        }
    }

    const double volume_extruded_filament = static_cast<double>(area_filament_cross_section) * static_cast<double>(delta_pos[E]);
    double accounted_volume = 0.0;
    if (m_track_retracted_filament) {
        if (!m_flushing && delta_pos[E] != 0.0f) {
            accounted_volume = m_used_filaments.apply_retraction_tracking(
                volume_extruded_filament,
                static_cast<size_t>(get_filament_id()),
                static_cast<double>(area_filament_cross_section) * static_cast<double>(m_parking_position),
                static_cast<double>(area_filament_cross_section) * static_cast<double>(m_extra_loading_move));
        }
    } else if (type == EMoveType::Extrude) {
        accounted_volume = volume_extruded_filament;
    }

    if (accounted_volume > 0.0) {
        if (m_extrusion_role == ExtrusionRole::erSupportMaterial || m_extrusion_role == ExtrusionRole::erSupportMaterialInterface || m_extrusion_role == ExtrusionRole::erSupportTransition)
            m_used_filaments.increase_support_caches(accounted_volume);
        else if (m_extrusion_role == ExtrusionRole::erWipeTower)
            m_used_filaments.increase_wipe_tower_caches(accounted_volume);
        else
            m_used_filaments.increase_model_caches(accounted_volume);
    }

    float overhang_width_ratio = 0.f;
    if (type == EMoveType::Extrude) {
        float area_toolpath_cross_section = static_cast<float>(volume_extruded_filament) / delta_xyz;
        // volume extruded filament / tool displacement = area toolpath cross section
        m_mm3_per_mm = area_toolpath_cross_section;

        if (m_forced_height > 0.0f)
            m_height = m_forced_height;
        else if (origin == G1DiscretizationOrigin::G1) {
            // Belt printers: G-code Z is belt travel, not a layer height
            if (m_result.belt_tilt_angle == 0.f && m_end_position[Z] > m_extruded_last_z + EPSILON)
                m_height = m_end_position[Z] - m_extruded_last_z;
        }

        if (m_height == 0.0f)
            m_height = DEFAULT_TOOLPATH_HEIGHT;

        if (m_end_position[Z] == 0.0f)
            m_end_position[Z] = m_height;

        if (origin == G1DiscretizationOrigin::G1)
            m_extruded_last_z = m_end_position[Z];
        // The queued blocks of the moves after the erased one follow them down the list.
        if (const std::optional<size_t> erased = m_options_z_corrector.update(m_height)) {
            for (TimeMachine& machine : m_time_processor.machines) {
                for (TimeBlock& block : machine.blocks) {
                    if (block.move_id > *erased)
                        --block.move_id;
                }
            }
        }

        if (m_forced_width > 0.0f)
            m_width = m_forced_width;
        else if (m_extrusion_role == erExternalPerimeter)
            // cross section: rectangle
            m_width = delta_pos[E] * static_cast<float>(M_PI * sqr(1.05f * filament_radius)) / (delta_xyz * m_height);
        else if (m_extrusion_role == erBridgeInfill || m_extrusion_role == erInternalBridgeInfill || m_extrusion_role == erNone)
            // cross section: circle
            m_width = static_cast<float>(m_result.filament_diameters[filament_id]) * std::sqrt(delta_pos[E] / delta_xyz);
        else
            // cross section: rectangle + 2 semicircles
            m_width = delta_pos[E] * static_cast<float>(M_PI * sqr(filament_radius)) / (delta_xyz * m_height) + static_cast<float>(1.0 - 0.25 * M_PI) * m_height;

        if (m_width == 0.0f)
            m_width = DEFAULT_TOOLPATH_WIDTH;

        // Orca: The overhang angle uses the full width, whether tagged or derived from extrusion. Legacy G-code has
        // no slice-plane spacing, which differs from the extrusion height when layers have different thicknesses.
        if (measures_overhang(m_extrusion_role))
            overhang_width_ratio = m_width / (m_overhang_z_distance > 0.0f ? m_overhang_z_distance : m_height);
        // clamp width to avoid artifacts which may arise from wrong values of m_height
        m_width = std::min(m_width, std::max(2.0f, 4.0f * m_height));
    }
    else if (type == EMoveType::Unretract && m_flushing) {
        int extruder_id = get_extruder_id();
        float volume_flushed_filament = area_filament_cross_section * delta_pos[E];
        if (m_remaining_volume[extruder_id] > volume_flushed_filament)
        {
            m_used_filaments.update_flush_per_filament(last_filament_id, volume_flushed_filament);
            m_remaining_volume[extruder_id] -= volume_flushed_filament;
        }
        else {
            m_used_filaments.update_flush_per_filament(last_filament_id, m_remaining_volume[extruder_id]);
            m_used_filaments.update_flush_per_filament(filament_id, volume_flushed_filament - m_remaining_volume[extruder_id]);
            m_remaining_volume[extruder_id] = 0.f;
        }
    }

    // time estimate section
    auto move_length = [](const AxisCoords& delta_pos) {
        float sq_xyz_length = sqr(delta_pos[X]) + sqr(delta_pos[Y]) + sqr(delta_pos[Z]);
        return (sq_xyz_length > 0.0f) ? std::sqrt(sq_xyz_length) : std::abs(delta_pos[E]);
    };

    auto is_extrusion_only_move = [](const AxisCoords& delta_pos) {
        return delta_pos[X] == 0.0f && delta_pos[Y] == 0.0f && delta_pos[Z] == 0.0f && delta_pos[E] != 0.0f;
    };

    float distance = move_length(delta_pos);
    assert(distance != 0.0f);
    float inv_distance = 1.0f / distance;

    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        if (!machine.enabled)
            continue;

        TimeMachine::State& curr = machine.curr;
        TimeMachine::State& prev = machine.prev;
        std::vector<TimeBlock>& blocks = machine.blocks;

        curr.feedrate = (delta_pos[E] == 0.0f) ?
            minimum_travel_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), m_feedrate) :
            minimum_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), m_feedrate);

        //BBS: calculeta enter and exit direction
        curr.enter_direction = { static_cast<float>(delta_pos[X]), static_cast<float>(delta_pos[Y]), static_cast<float>(delta_pos[Z]) };
        float norm = curr.enter_direction.norm();
        if (!is_extrusion_only_move(delta_pos))
            curr.enter_direction = curr.enter_direction / norm;
        curr.exit_direction = curr.enter_direction;
        // Orca: a smooth arc meets the moves around it along its tangents, not along its end chords.
        if (m_smooth_arc) {
            if (m_smooth_arc->first_chord)
                curr.enter_direction = m_smooth_arc->start_tangent;
            if (m_smooth_arc->last_chord)
                curr.exit_direction = m_smooth_arc->end_tangent;
        }
        curr.jd_unit_vec = Vec4f(static_cast<float>(delta_pos[X]),
                                 static_cast<float>(delta_pos[Y]),
                                 static_cast<float>(delta_pos[Z]),
                                 static_cast<float>(delta_pos[E])).normalized();

        TimeBlock block;
        block.move_type = type;
        // stamp the current SKIPPABLE type onto the block. Stamped stTimelapse inside the fleet-wide
        // time_lapse_gcode regions; byte-inert because nothing reads the stamp until the injector
        // consumes it.
        block.skippable_type = m_skippable_type;
        //BBS: don't calculate travel time into extrusion path, except travel inside start and end gcode.
        block.role = (type != EMoveType::Travel || m_extrusion_role == erCustom) ? m_extrusion_role : erNone;
        block.distance = distance;
        block.g1_line_id = m_g1_line_id;
        block.move_id = static_cast<unsigned int>(m_result.moves.size());
        block.remaining_internal_g1_lines = remaining_internal_g1_lines.has_value() ? *remaining_internal_g1_lines : 0;
        block.layer_id = std::max<unsigned int>(1, m_layer_id);
        block.flags.prepare_stage = m_processing_start_custom_gcode;

        //BBS: limite the cruise according to centripetal acceleration
        //Only need to handle when both prev and curr segment has movement in x-y plane
        // Orca: a smooth arc takes its own radius. The estimate below would read the turn from the previous
        // move into the arc's first chord as its curvature.
        if (m_smooth_arc)
            curr.feedrate = std::min(curr.feedrate, std::sqrt(get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) * m_smooth_arc->radius));
        else if (m_flavor != gcfKlipper && (prev.exit_direction(0) != 0.0f || prev.exit_direction(1) != 0.0f) &&
            (curr.enter_direction(0) != 0.0f || curr.enter_direction(1) != 0.0f)) {
            Vec3f v1 = prev.exit_direction;
            v1(2, 0) = 0.0f;
            v1.normalize();
            Vec3f v2 = curr.enter_direction;
            v2(2, 0) = 0.0f;
            v2.normalize();
            float norm_diff = (v2 - v1).norm();
            //BBS: don't need to consider limitation of centripetal acceleration
            //when angle changing is larger than 28.96 degree or two lines are almost collinear.
            //Attention!!! these two value must be same with MC side.
            if (norm_diff < 0.5f && norm_diff > 0.00001f) {
                //BBS: calculate angle
                float dot = v1(0) * v2(0) + v1(1) * v2(1);
                float cross = v1(0) * v2(1) - v1(1) * v2(0);
                float angle = float(atan2(double(cross), double(dot)));
                float sin_theta_2 = sqrt((1.0f - cos(angle)) * 0.5f);
                float r = sqrt(sqr(delta_pos[X]) + sqr(delta_pos[Y])) * 0.5 / sin_theta_2;
                float acc = get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i));
                curr.feedrate = std::min(curr.feedrate, sqrt(acc * r));
            }
        }

        if (m_flavor == gcfKlipper && !is_extrusion_only_move(delta_pos)) {
            const float max_velocity = get_axis_max_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), X, m_machine_config_idx);
            if (max_velocity > 0.0f)
                curr.feedrate = std::min(curr.feedrate, max_velocity);
        }
        // Klipper applies E limits to retractions and moves without XY motion,
        // not to positive extrusion along a printing path.
        const bool limit_extruder = m_flavor != gcfKlipper || delta_pos[E] < 0.0 ||
                                    (delta_pos[X] == 0.0 && delta_pos[Y] == 0.0);
        // calculates block cruise feedrate
        float min_feedrate_factor = 1.0f;
        for (unsigned char a = X; a <= E; ++a) {
            curr.axis_feedrate[a] = curr.feedrate * delta_pos[a] * inv_distance;
            if (a == E)
                curr.axis_feedrate[a] *= machine.extrude_factor_override_percentage;

            curr.abs_axis_feedrate[a] = std::abs(curr.axis_feedrate[a]);
            if (curr.abs_axis_feedrate[a] != 0.0f && (a != E || limit_extruder) &&
                (m_flavor != gcfKlipper || a == Z || a == E)) {
                float axis_max_feedrate = get_axis_max_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a), m_machine_config_idx);
                if (axis_max_feedrate != 0.0f) min_feedrate_factor = std::min<float>(min_feedrate_factor, axis_max_feedrate / curr.abs_axis_feedrate[a]);
            }
        }
        //BBS: update curr.feedrate
        curr.feedrate *= min_feedrate_factor;
        block.feedrate_profile.cruise = curr.feedrate;

        if (min_feedrate_factor < 1.0f) {
            for (unsigned char a = X; a <= E; ++a) {
                curr.axis_feedrate[a] *= min_feedrate_factor;
                curr.abs_axis_feedrate[a] *= min_feedrate_factor;
            }
        }

        // calculates block acceleration
        float acceleration;
        if (m_flavor == gcfKlipper && is_extrusion_only_move(delta_pos)) {
            // Klipper's max_extrude_only_accel. machine_max_acceleration_e is optional and some
            // shipped profiles leave it at 0, so keep the non-zero retract fallback.
            acceleration = get_axis_max_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), E, m_machine_config_idx);
            if (acceleration <= 0.0f)
                acceleration = get_retract_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i));
        } else
            acceleration =
                (m_flavor == gcfKlipper) ? get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) :
                (type == EMoveType::Travel) ? get_travel_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) :
                (is_extrusion_only_move(delta_pos) ?
                    get_retract_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) :
                    get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)));

        //BBS
        for (unsigned char a = X; a <= E; ++a) {
            if ((a == E && !limit_extruder) || (m_flavor == gcfKlipper && (a == X || a == Y)))
                continue;
            float axis_max_acceleration = get_axis_max_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a), m_machine_config_idx);
            // An unset (0) limit means "no limit", as in the feedrate loop above. Only the Klipper
            // planner divides by the block acceleration, so leave the Marlin path as it was.
            if (m_flavor == gcfKlipper && axis_max_acceleration <= 0.0f)
                continue;
            if (acceleration * std::abs(delta_pos[a]) * inv_distance > axis_max_acceleration)
                acceleration = axis_max_acceleration / (std::abs(delta_pos[a]) * inv_distance);
        }

        block.acceleration = acceleration;
        if (m_flavor == gcfKlipper) {
            block.junction_deviation = get_junction_deviation(static_cast<PrintEstimatedStatistics::ETimeMode>(i), acceleration);
            const float cruise_acceleration = machine.requested_accel_to_decel >= 0.0f ?
                std::min(machine.acceleration, machine.requested_accel_to_decel) :
                machine.acceleration * (1.0f - machine.minimum_cruise_ratio);
            block.mcr_delta_v2 = 2.0f * distance * std::min(acceleration, cruise_acceleration);
        }

        static const float PREVIOUS_FEEDRATE_THRESHOLD = 0.0001f;
        const bool has_prev_move = !blocks.empty() && prev.feedrate > PREVIOUS_FEEDRATE_THRESHOLD;

        // Orca: junction deviation where the firmware uses it (Klipper always, Marlin 2 with M205 J).
        // Negative leaves the classic jerk path below unchanged.
        const float vmax_junction_jd = calc_vmax_junction_deviation(block, prev, curr, has_prev_move,
                                                                    static_cast<PrintEstimatedStatistics::ETimeMode>(i));
        const bool use_junction_deviation = vmax_junction_jd >= 0.0f;

        // calculates block exit feedrate. Junction deviation has no per axis jerk floor, so a move is
        // free to start from rest.
        curr.safe_feedrate = use_junction_deviation ? 0.0f : block.feedrate_profile.cruise;

        if (!use_junction_deviation) {
            for (unsigned char a = X; a <= E; ++a) {
                float axis_max_jerk = get_axis_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a));
                if (curr.abs_axis_feedrate[a] > axis_max_jerk)
                    curr.safe_feedrate = std::min(curr.safe_feedrate, axis_max_jerk);
            }
        }

        block.feedrate_profile.exit = curr.safe_feedrate;

        // calculates block entry feedrate
        float vmax_junction = use_junction_deviation ? vmax_junction_jd : curr.safe_feedrate;
        // Orca: the chords of a smooth arc do not meet at jerk limited corners.
        if (!use_junction_deviation && has_prev_move && m_smooth_arc && !m_smooth_arc->first_chord)
            vmax_junction = std::min(prev.feedrate, block.feedrate_profile.cruise);
        else if (!use_junction_deviation && has_prev_move) {
            bool prev_speed_larger = prev.feedrate > block.feedrate_profile.cruise;
            float smaller_speed_factor = prev_speed_larger ? (block.feedrate_profile.cruise / prev.feedrate) : (prev.feedrate / block.feedrate_profile.cruise);
            // Pick the smaller of the nominal speeds. Higher speed shall not be achieved at the junction during coasting.
            vmax_junction = prev_speed_larger ? block.feedrate_profile.cruise : prev.feedrate;

            float v_factor = 1.0f;
            bool limited = false;

            for (unsigned char a = X; a <= E; ++a) {
                // Limit an axis. We have to differentiate coasting from the reversal of an axis movement, or a full stop.
                if (a == X) {
                    Vec3f exit_v = prev.feedrate * (prev.exit_direction);
                    if (prev_speed_larger)
                        exit_v *= smaller_speed_factor;
                    Vec3f entry_v = block.feedrate_profile.cruise * (curr.enter_direction);
                    Vec3f jerk_v = entry_v - exit_v;
                    jerk_v = Vec3f(abs(jerk_v.x()), abs(jerk_v.y()), abs(jerk_v.z()));
                    Vec3f max_xyz_jerk_v = get_xyz_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i));

                    for (size_t i = 0; i < 3; i++)
                    {
                        if (jerk_v[i] > max_xyz_jerk_v[i]) {
                            v_factor *= max_xyz_jerk_v[i] / jerk_v[i];
                            jerk_v *= v_factor;
                            limited = true;
                        }
                    }
                }
                else if (a == Y || a == Z) {
                    continue;
                }
                else {
                    float v_exit = prev.axis_feedrate[a];
                    float v_entry = curr.axis_feedrate[a];

                    if (prev_speed_larger)
                        v_exit *= smaller_speed_factor;

                    if (limited) {
                        v_exit *= v_factor;
                        v_entry *= v_factor;
                    }

                    // Calculate the jerk depending on whether the axis is coasting in the same direction or reversing a direction.
                    float jerk =
                        (v_exit > v_entry) ?
                        (((v_entry > 0.0f) || (v_exit < 0.0f)) ?
                            // coasting
                            (v_exit - v_entry) :
                            // axis reversal
                            std::max(v_exit, -v_entry)) :
                        // v_exit <= v_entry
                        (((v_entry < 0.0f) || (v_exit > 0.0f)) ?
                            // coasting
                            (v_entry - v_exit) :
                            // axis reversal
                            std::max(-v_exit, v_entry));


                    float axis_max_jerk = get_axis_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a));
                    if (jerk > axis_max_jerk) {
                        v_factor *= axis_max_jerk / jerk;
                        limited = true;
                    }
                }
            }

            if (limited)
                vmax_junction *= v_factor;

            // Now the transition velocity is known, which maximizes the shared exit / entry velocity while
            // respecting the jerk factors, it may be possible, that applying separate safe exit / entry velocities will achieve faster prints.
            float vmax_junction_threshold = vmax_junction * 0.99f;

            // Not coasting. The machine will stop and start the movements anyway, better to start the segment from start.
            if (prev.safe_feedrate > vmax_junction_threshold && curr.safe_feedrate > vmax_junction_threshold)
                vmax_junction = curr.safe_feedrate;
        }

        float v_allowable = max_allowable_speed(-acceleration, curr.safe_feedrate, block.distance);
        block.feedrate_profile.entry = std::min(vmax_junction, v_allowable);

        block.max_entry_speed = vmax_junction;
        if (m_flavor == gcfKlipper && has_prev_move) {
            const TimeBlock& previous = blocks.back();
            block.max_entry_speed = std::min(block.max_entry_speed,
                                             std::sqrt(sqr(previous.max_entry_speed) + 2.0f * previous.distance * previous.acceleration));
            block.max_mcr_entry_speed_sqr = std::min(sqr(block.max_entry_speed), previous.max_mcr_entry_speed_sqr + previous.mcr_delta_v2);
        }
        block.flags.nominal_length = (block.feedrate_profile.cruise <= v_allowable);
        // The planner calculates the trapezoid.
        block.flags.recalculate = true;
        block.safe_feedrate = curr.safe_feedrate;

        // updates previous
        prev = curr;

        blocks.push_back(block);
        if (m_flavor == gcfKlipper && blocks.size() > 1)
            machine.klipper_junction_flush -= distance / curr.feedrate;
    }

    if (m_flavor == gcfKlipper ? m_time_processor.machines[0].klipper_junction_flush <= 0.0f :
        m_time_processor.machines[0].blocks.size() > TimeProcessor::Planner::refresh_threshold)
        calculate_time(m_result, TimeProcessor::Planner::queue_size);

    const Vec3f plate_offset = {(float) m_x_offset, (float) m_y_offset, 0.0f};

    // Orca: a tagged wall that starts on an overhang is an outer wall for the seam detector only.
    if (type == EMoveType::Extrude && m_outer_overhang_pending) {
        m_outer_overhang_candidate = m_extrusion_role == erOverhangPerimeter;
        m_outer_overhang_pending = false;
    }
    const bool external_for_seam = m_extrusion_role == erExternalPerimeter ||
                                   (m_extrusion_role == erOverhangPerimeter && m_outer_overhang_candidate);

    if (m_seams_detector.is_active()) {
        // check for seam starting vertex
        if (type == EMoveType::Extrude && external_for_seam) {
            //BBS: m_result.moves.back().position has plate offset, must minus plate offset before calculate the real seam position
            const Vec3f new_pos = m_result.moves.back().position - m_extruder_offsets[filament_id] - plate_offset;
            if (!m_seams_detector.has_first_vertex()) {
                m_seams_detector.set_first_vertex(new_pos);
            } else if (m_detect_layer_based_on_tag) {
            // We may have sloped loop, drop any previous start pos if we have z increment
            const std::optional<Vec3f> first_vertex = m_seams_detector.get_first_vertex();
            if (new_pos.z() > first_vertex->z()) {
                m_seams_detector.set_first_vertex(new_pos);
                }
            }
        }
        // check for seam ending vertex and store the resulting move
        else if ((type != EMoveType::Extrude || (m_extrusion_role != erExternalPerimeter && m_extrusion_role != erOverhangPerimeter)) && m_seams_detector.has_first_vertex()) {
            auto set_end_position = [this](const Vec3f& pos) {
                m_end_position[X] = pos.x(); m_end_position[Y] = pos.y(); m_end_position[Z] = pos.z();
            };

            const Vec3f curr_pos(m_end_position[X], m_end_position[Y], m_end_position[Z]);
            //BBS: m_result.moves.back().position has plate offset, must minus plate offset before calculate the real seam position
            const Vec3f new_pos = m_result.moves.back().position - m_extruder_offsets[filament_id] - plate_offset;
            const std::optional<Vec3f> first_vertex = m_seams_detector.get_first_vertex();
            // the threshold value = 0.0625f == 0.25 * 0.25 is arbitrary, we may find some smarter condition later

            if ((new_pos - *first_vertex).squaredNorm() < 0.0625f) {
                set_end_position(0.5f * (new_pos + *first_vertex) + m_z_offset * Vec3f::UnitZ());
                store_move_vertex(EMoveType::Seam);
                set_end_position(curr_pos);
            }

            m_seams_detector.activate(false);
            m_outer_overhang_candidate = false;
        }
    }
    else if (type == EMoveType::Extrude && external_for_seam) {
        m_seams_detector.activate(true);
        m_seams_detector.set_first_vertex(m_result.moves.back().position - m_extruder_offsets[filament_id] - plate_offset);
    }

    if (type == EMoveType::Extrude)
        store_mass(filament_id, area_filament_cross_section * delta_pos[E]);

    // store move
    store_move_vertex(type);
    m_result.moves.back().overhang_width_ratio = overhang_width_ratio;
}

void GCodeProcessor::process_VG1(const GCodeReader::GCodeLine& line)
{
    int filament_id = get_filament_id();
    int last_filament_id = get_last_filament_id();
    float filament_diameter = (static_cast<size_t>(filament_id) < m_result.filament_diameters.size()) ? m_result.filament_diameters[filament_id] : m_result.filament_diameters.back();
    float filament_radius = 0.5f * filament_diameter;
    float area_filament_cross_section = static_cast<float>(M_PI) * sqr(filament_radius);

    auto absolute_position = [this](Axis axis, const GCodeReader::GCodeLine& lineG1) {
        bool is_relative = (m_global_positioning_type == EPositioningType::Relative);
        if (axis == E)
            is_relative |= (m_e_local_positioning_type == EPositioningType::Relative);

        if (lineG1.has(Slic3r::Axis(axis))) {
            float lengthsScaleFactor = (m_units == EUnits::Inches) ? INCHES_TO_MM : 1.0f;
            float ret = lineG1.value(Slic3r::Axis(axis)) * lengthsScaleFactor;
            return is_relative ? m_start_position[axis] + ret : m_origin[axis] + ret;
        }
        else
            return m_start_position[axis];
        };

    auto move_type = [this](const AxisCoords& delta_pos) {
        EMoveType type = EMoveType::Noop;

        if (m_wiping)
            type = EMoveType::Wipe;
        else if (delta_pos[E] < 0.0f)
            type = (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f || delta_pos[Z] != 0.0f) ? EMoveType::Travel : EMoveType::Retract;
        else if (delta_pos[E] > 0.0f) {
            if (delta_pos[X] == 0.0f && delta_pos[Y] == 0.0f)
                type = (delta_pos[Z] == 0.0f) ? EMoveType::Unretract : EMoveType::Travel;
            else if (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f)
                type = EMoveType::Extrude;
        }
        else if (delta_pos[X] != 0.0f || delta_pos[Y] != 0.0f || delta_pos[Z] != 0.0f)
            type = EMoveType::Travel;

        return type;
        };

    // A virtual move has no G1 line in the exported G-code, so it is not counted in m_g1_line_id.

    // enable processing of lines M201/M203/M204/M205
    m_time_processor.machine_envelope_processing_enabled = true;

    // updates axes positions from line
    for (unsigned char a = X; a <= E; ++a) {
        m_end_position[a] = absolute_position((Axis)a, line);
    }

    // updates feedrate from line, if present
    if (line.has_f())
        m_feedrate = line.f() * MMMIN_TO_MMSEC;

    // calculates movement deltas
    float max_abs_delta = 0.0f;
    AxisCoords delta_pos;
    for (unsigned char a = X; a <= E; ++a) {
        delta_pos[a] = m_end_position[a] - m_start_position[a];
        max_abs_delta = std::max<float>(max_abs_delta, std::abs(delta_pos[a]));
    }

    // no displacement, return
    if (max_abs_delta == 0.0f)
        return;

    EMoveType type = move_type(delta_pos);
    // BBS: now we only support virtual flush
    if (EMoveType::Unretract == type && m_virtual_flushing) {
        int extruder_id = get_extruder_id();
        float volume_flushed_filament = area_filament_cross_section * delta_pos[E];
        if (m_remaining_volume[extruder_id] > volume_flushed_filament)
        {
            m_used_filaments.update_flush_per_filament(last_filament_id, volume_flushed_filament);
            m_remaining_volume[extruder_id] -= volume_flushed_filament;
        }
        else {
            m_used_filaments.update_flush_per_filament(last_filament_id, m_remaining_volume[extruder_id]);
            m_used_filaments.update_flush_per_filament(filament_id, volume_flushed_filament - m_remaining_volume[extruder_id]);
            m_remaining_volume[extruder_id] = 0.f;
        }
    }

    if (line.has_f())
        m_feedrate = line.f() * MMMIN_TO_MMSEC;

    // time estimate section
    auto move_length = [](const AxisCoords& delta_pos) {
        float sq_xyz_length = sqr(delta_pos[X]) + sqr(delta_pos[Y]) + sqr(delta_pos[Z]);
        return (sq_xyz_length > 0.0f) ? std::sqrt(sq_xyz_length) : std::abs(delta_pos[E]);
    };

    auto is_extrusion_only_move = [](const AxisCoords& delta_pos) {
        return delta_pos[X] == 0.0f && delta_pos[Y] == 0.0f && delta_pos[Z] == 0.0f && delta_pos[E] != 0.0f;
    };

    float distance = move_length(delta_pos);
    assert(distance != 0.0f);
    float inv_distance = 1.0f / distance;

    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        if (!machine.enabled)
            continue;

        TimeMachine::State& curr = machine.curr;
        TimeMachine::State& prev = machine.prev;
        std::vector<TimeBlock>& blocks = machine.blocks;

        curr.feedrate = (delta_pos[E] == 0.0f) ?
            minimum_travel_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), m_feedrate) :
            minimum_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), m_feedrate);

        //BBS: calculeta enter and exit direction
        curr.enter_direction = { static_cast<float>(delta_pos[X]), static_cast<float>(delta_pos[Y]), static_cast<float>(delta_pos[Z]) };
        float norm = curr.enter_direction.norm();
        if (!is_extrusion_only_move(delta_pos))
            curr.enter_direction = curr.enter_direction / norm;
        curr.exit_direction = curr.enter_direction;
        curr.jd_unit_vec = Vec4f(static_cast<float>(delta_pos[X]),
                                 static_cast<float>(delta_pos[Y]),
                                 static_cast<float>(delta_pos[Z]),
                                 static_cast<float>(delta_pos[E])).normalized();

        TimeBlock block;
        block.move_type = type;
        // stamp the current SKIPPABLE type onto the block. Stamped stTimelapse inside the fleet-wide
        // time_lapse_gcode regions; byte-inert because nothing reads the stamp until the injector
        // consumes it.
        block.skippable_type = m_skippable_type;
        //BBS: don't calculate travel time into extrusion path, except travel inside start and end gcode.
        block.role = (type != EMoveType::Travel || m_extrusion_role == erCustom) ? m_extrusion_role : erNone;
        block.distance = distance;
        block.g1_line_id = m_g1_line_id;
        block.layer_id = std::max<unsigned int>(1, m_layer_id);
        block.flags.prepare_stage = m_processing_start_custom_gcode;

        //BBS: limite the cruise according to centripetal acceleration
        //Only need to handle when both prev and curr segment has movement in x-y plane
        if ((prev.exit_direction(0) != 0.0f || prev.exit_direction(1) != 0.0f) &&
            (curr.enter_direction(0) != 0.0f || curr.enter_direction(1) != 0.0f)) {
            Vec3f v1 = prev.exit_direction;
            v1(2, 0) = 0.0f;
            v1.normalize();
            Vec3f v2 = curr.enter_direction;
            v2(2, 0) = 0.0f;
            v2.normalize();
            float norm_diff = (v2 - v1).norm();
            //BBS: don't need to consider limitation of centripetal acceleration
            //when angle changing is larger than 28.96 degree or two lines are almost collinear.
            //Attention!!! these two value must be same with MC side.
            if (norm_diff < 0.5f && norm_diff > 0.00001f) {
                //BBS: calculate angle
                float dot = v1(0) * v2(0) + v1(1) * v2(1);
                float cross = v1(0) * v2(1) - v1(1) * v2(0);
                float angle = float(atan2(double(cross), double(dot)));
                float sin_theta_2 = sqrt((1.0f - cos(angle)) * 0.5f);
                float r = sqrt(sqr(delta_pos[X]) + sqr(delta_pos[Y])) * 0.5 / sin_theta_2;
                float acc = get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i));
                curr.feedrate = std::min(curr.feedrate, sqrt(acc * r));
            }
        }

        // calculates block cruise feedrate
        float min_feedrate_factor = 1.0f;
        for (unsigned char a = X; a <= E; ++a) {
            curr.axis_feedrate[a] = curr.feedrate * delta_pos[a] * inv_distance;
            if (a == E)
                curr.axis_feedrate[a] *= machine.extrude_factor_override_percentage;

            curr.abs_axis_feedrate[a] = std::abs(curr.axis_feedrate[a]);
            if (curr.abs_axis_feedrate[a] != 0.0f) {
                float axis_max_feedrate = get_axis_max_feedrate(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a), m_machine_config_idx);
                if (axis_max_feedrate != 0.0f) min_feedrate_factor = std::min<float>(min_feedrate_factor, axis_max_feedrate / curr.abs_axis_feedrate[a]);
            }
        }
        //BBS: update curr.feedrate
        curr.feedrate *= min_feedrate_factor;
        block.feedrate_profile.cruise = curr.feedrate;

        if (min_feedrate_factor < 1.0f) {
            for (unsigned char a = X; a <= E; ++a) {
                curr.axis_feedrate[a] *= min_feedrate_factor;
                curr.abs_axis_feedrate[a] *= min_feedrate_factor;
            }
        }

        // calculates block acceleration
        float acceleration =
            (type == EMoveType::Travel) ? get_travel_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) :
            (is_extrusion_only_move(delta_pos) ?
                get_retract_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)) :
                get_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i)));

        //BBS
        for (unsigned char a = X; a <= E; ++a) {
            float axis_max_acceleration = get_axis_max_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a), m_machine_config_idx);
            if (acceleration * std::abs(delta_pos[a]) * inv_distance > axis_max_acceleration)
                acceleration = axis_max_acceleration / (std::abs(delta_pos[a]) * inv_distance);
        }

        block.acceleration = acceleration;

        static const float PREVIOUS_FEEDRATE_THRESHOLD = 0.0001f;
        const bool has_prev_move = !blocks.empty() && prev.feedrate > PREVIOUS_FEEDRATE_THRESHOLD;

        // Orca: junction deviation where the firmware uses it (Klipper always, Marlin 2 with M205 J).
        // Negative leaves the classic jerk path below unchanged.
        const float vmax_junction_jd = calc_vmax_junction_deviation(block, prev, curr, has_prev_move,
                                                                    static_cast<PrintEstimatedStatistics::ETimeMode>(i));
        const bool use_junction_deviation = vmax_junction_jd >= 0.0f;

        // calculates block exit feedrate. Junction deviation has no per axis jerk floor, so a move is
        // free to start from rest.
        curr.safe_feedrate = use_junction_deviation ? 0.0f : block.feedrate_profile.cruise;

        if (!use_junction_deviation) {
            for (unsigned char a = X; a <= E; ++a) {
                float axis_max_jerk = get_axis_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a));
                if (curr.abs_axis_feedrate[a] > axis_max_jerk)
                    curr.safe_feedrate = std::min(curr.safe_feedrate, axis_max_jerk);
            }
        }

        block.feedrate_profile.exit = curr.safe_feedrate;

        // calculates block entry feedrate
        float vmax_junction = use_junction_deviation ? vmax_junction_jd : curr.safe_feedrate;
        if (!use_junction_deviation && has_prev_move) {
            bool prev_speed_larger = prev.feedrate > block.feedrate_profile.cruise;
            float smaller_speed_factor = prev_speed_larger ? (block.feedrate_profile.cruise / prev.feedrate) : (prev.feedrate / block.feedrate_profile.cruise);
            // Pick the smaller of the nominal speeds. Higher speed shall not be achieved at the junction during coasting.
            vmax_junction = prev_speed_larger ? block.feedrate_profile.cruise : prev.feedrate;

            float v_factor = 1.0f;
            bool limited = false;

            for (unsigned char a = X; a <= E; ++a) {
                // Limit an axis. We have to differentiate coasting from the reversal of an axis movement, or a full stop.
                if (a == X) {
                    Vec3f exit_v = prev.feedrate * (prev.exit_direction);
                    if (prev_speed_larger)
                        exit_v *= smaller_speed_factor;
                    Vec3f entry_v = block.feedrate_profile.cruise * (curr.enter_direction);
                    Vec3f jerk_v = entry_v - exit_v;
                    jerk_v = Vec3f(abs(jerk_v.x()), abs(jerk_v.y()), abs(jerk_v.z()));
                    Vec3f max_xyz_jerk_v = get_xyz_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i));

                    for (size_t i = 0; i < 3; i++)
                    {
                        if (jerk_v[i] > max_xyz_jerk_v[i]) {
                            v_factor *= max_xyz_jerk_v[i] / jerk_v[i];
                            jerk_v *= v_factor;
                            limited = true;
                        }
                    }
                }
                else if (a == Y || a == Z) {
                    continue;
                }
                else {
                    float v_exit = prev.axis_feedrate[a];
                    float v_entry = curr.axis_feedrate[a];

                    if (prev_speed_larger)
                        v_exit *= smaller_speed_factor;

                    if (limited) {
                        v_exit *= v_factor;
                        v_entry *= v_factor;
                    }

                    // Calculate the jerk depending on whether the axis is coasting in the same direction or reversing a direction.
                    float jerk =
                        (v_exit > v_entry) ?
                        (((v_entry > 0.0f) || (v_exit < 0.0f)) ?
                            // coasting
                            (v_exit - v_entry) :
                            // axis reversal
                            std::max(v_exit, -v_entry)) :
                        // v_exit <= v_entry
                        (((v_entry < 0.0f) || (v_exit > 0.0f)) ?
                            // coasting
                            (v_entry - v_exit) :
                            // axis reversal
                            std::max(-v_exit, v_entry));


                    float axis_max_jerk = get_axis_max_jerk(static_cast<PrintEstimatedStatistics::ETimeMode>(i), static_cast<Axis>(a));
                    if (jerk > axis_max_jerk) {
                        v_factor *= axis_max_jerk / jerk;
                        limited = true;
                    }
                }
            }

            if (limited)
                vmax_junction *= v_factor;

            // Now the transition velocity is known, which maximizes the shared exit / entry velocity while
            // respecting the jerk factors, it may be possible, that applying separate safe exit / entry velocities will achieve faster prints.
            float vmax_junction_threshold = vmax_junction * 0.99f;

            // Not coasting. The machine will stop and start the movements anyway, better to start the segment from start.
            if (prev.safe_feedrate > vmax_junction_threshold && curr.safe_feedrate > vmax_junction_threshold)
                vmax_junction = curr.safe_feedrate;
        }

        float v_allowable = max_allowable_speed(-acceleration, curr.safe_feedrate, block.distance);
        block.feedrate_profile.entry = std::min(vmax_junction, v_allowable);

        block.max_entry_speed = vmax_junction;
        block.flags.nominal_length = (block.feedrate_profile.cruise <= v_allowable);
        // The planner calculates the trapezoid.
        block.flags.recalculate = true;
        block.safe_feedrate = curr.safe_feedrate;

        // updates previous
        prev = curr;

        blocks.push_back(block);
    }

    // do not save the move
}

bool GCodeProcessor::has_inline_tag(std::string_view comment, ETags tag)
{
    // Splitting on semicolons supports both an existing human-readable comment and an appended marker. The two tag
    // dialects spell a marker alike but for its spacing, which trimming drops, so either dialect's marker matches.
    const auto trim = [](std::string_view value) {
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
            value.remove_prefix(1);
        while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
            value.remove_suffix(1);
        return value;
    };
    const std::string_view marker = trim(reserved_tag(tag, false));
    while (!comment.empty()) {
        const size_t separator = comment.find(';');
        if (trim(comment.substr(0, separator)) == marker)
            return true;
        comment = separator == std::string_view::npos ? std::string_view{} : comment.substr(separator + 1);
    }
    return false;
}

GCodeProcessorResult::OverhangRuns GCodeProcessor::take_overhang_profile(const GCodeReader::GCodeLine& line, ETags type)
{
    if (m_overhang_profile_samples == 0)
        return {};
    // A profile is inert until an exact standalone marker in this motion's inline comment binds it.
    const bool apply_overhang_profile = has_inline_tag(line.comment(), type == ETags::Overhang_Arc ?
        ETags::Overhang_Arc_Apply : ETags::Overhang_Line_Apply);

    // Feedrate-only G1 commands may be inserted between metadata and the extrusion.
    if (type == ETags::Overhang_Line && !apply_overhang_profile &&
        !line.has_x() && !line.has_y() && !line.has_z() && !line.has_e())
        return {};

    // Every motion consumes the candidate, marked or not. Missing chunks or a missing marker leave the scalar
    // fallback untouched, so a removed or inserted line cannot carry a profile to an unmarked move.
    GCodeProcessorResult::OverhangRuns overhang_profile;
    if (apply_overhang_profile && m_overhang_profile_type == type)
        overhang_profile.swap(m_overhang_profile);
    else
        m_overhang_profile.clear();
    // Orca: An inline marker alone is not metadata: two empty containers also have matching sizes.
    // Require the minimum valid profile length. A role the metadata does not measure stays N/A, whatever
    // profile a foreign file attaches to it. The Overhang view becomes available once the profile colours an
    // extrusion the result keeps.
    if (!apply_overhang_profile || !measures_overhang(m_extrusion_role) || m_overhang_profile_samples < 2 ||
        GCodeProcessorResult::overhang_cells(overhang_profile) != m_overhang_profile_samples)
        overhang_profile.clear();
    m_overhang_profile_samples = 0;
    return overhang_profile;
}

void GCodeProcessor::process_G2_G3(const GCodeReader::GCodeLine& line, bool clockwise)
{
    const GCodeProcessorResult::OverhangRuns overhang_profile = take_overhang_profile(line, ETags::Overhang_Arc);
    m_open_overhang_line_profile = 0;

    enum class EFitting { None, IJ, R };
    std::string_view axis_pos_I;
    std::string_view axis_pos_J;
    EFitting fitting = EFitting::None;
    if (line.has('R')) {
        fitting = EFitting::R;
    } else {
        axis_pos_I = line.axis_pos('I');
        axis_pos_J = line.axis_pos('J');
        if (! axis_pos_I.empty() || ! axis_pos_J.empty())
            fitting = EFitting::IJ;
    }

    if (fitting == EFitting::None)
        return;

    int filament_id = get_filament_id();
    const float filament_diameter = (static_cast<size_t>(filament_id) < m_result.filament_diameters.size()) ? m_result.filament_diameters[filament_id] : m_result.filament_diameters.back();
    const float filament_radius = 0.5f * filament_diameter;
    const float area_filament_cross_section = static_cast<float>(M_PI) * sqr(filament_radius);

    AxisCoords end_position = m_start_position;
    for (unsigned char a = X; a <= E; ++a) {
        end_position[a] = extract_absolute_position_on_axis((Axis)a, line, double(area_filament_cross_section));
    }

    // relative center
    Vec3f rel_center = Vec3f::Zero();
#ifndef NDEBUG
    double radius = 0.0;
#endif // NDEBUG
    if (fitting == EFitting::R) {
        float r;
        if (!line.has_value('R', r) || r == 0.0f)
            return;
#ifndef NDEBUG
        radius = (double)std::abs(r);
#endif // NDEBUG
        const Vec2f start_pos((float)m_start_position[X], (float)m_start_position[Y]);
        const Vec2f end_pos((float)end_position[X], (float)end_position[Y]);
        const Vec2f c = Geometry::ArcWelder::arc_center(start_pos, end_pos, r, !clockwise);
        rel_center.x() = c.x() - m_start_position[X];
        rel_center.y() = c.y() - m_start_position[Y];
    }
    else {
        assert(fitting == EFitting::IJ);
        if (! axis_pos_I.empty() && ! line.has_value(axis_pos_I, rel_center.x()))
            return;
        if (! axis_pos_J.empty() && ! line.has_value(axis_pos_J, rel_center.y()))
            return;
    }

    // scale center, if needed
    if (m_units == EUnits::Inches)
        rel_center *= INCHES_TO_MM;

    struct Arc
    {
        Vec3d start{ Vec3d::Zero() };
        Vec3d end{ Vec3d::Zero() };
        Vec3d center{ Vec3d::Zero() };

        double angle{ 0.0 };
        double delta_x() const { return end.x() - start.x(); }
        double delta_y() const { return end.y() - start.y(); }
        double delta_z() const { return end.z() - start.z(); }

        double length() const { return angle * start_radius(); }
        double travel_length() const { return std::sqrt(sqr(length()) + sqr(delta_z())); }
        double start_radius() const { return (start - center).norm(); }
        double end_radius() const { return (end - center).norm(); }

        Vec3d relative_start() const { return start - center; }
        Vec3d relative_end() const { return end - center; }

        bool is_full_circle() const { return std::abs(delta_x()) < EPSILON && std::abs(delta_y()) < EPSILON; }
    };

    Arc arc;

    // arc start endpoint
    arc.start = Vec3d(m_start_position[X], m_start_position[Y], m_start_position[Z]);

    // arc center
    arc.center = arc.start + rel_center.cast<double>();

    // arc end endpoint
    arc.end = Vec3d(end_position[X], end_position[Y], end_position[Z]);

    // radii
    if (std::abs(arc.end_radius() - arc.start_radius()) > 0.001) {
        // what to do ???
    }

    assert(fitting != EFitting::R || std::abs(radius - arc.start_radius()) < EPSILON);

    // updates feedrate from line
    std::optional<float> feedrate;
    if (line.has_f()) {
        // feedrate = m_feed_multiply.current * line.f() * MMMIN_TO_MMSEC;
        feedrate = 1.0f * line.f() * MMMIN_TO_MMSEC;
    }

    // updates extrusion from line
    std::optional<float> extrusion;
    if (line.has_e())
        extrusion = end_position[E] - m_start_position[E];

    // relative arc endpoints
    const Vec3d rel_arc_start = arc.relative_start();
    const Vec3d rel_arc_end   = arc.relative_end();

    // arc angle
    if (arc.is_full_circle())
        arc.angle = 2.0 * PI;
    else {
        arc.angle = std::atan2(rel_arc_start.x() * rel_arc_end.y() - rel_arc_start.y() * rel_arc_end.x(),
            rel_arc_start.x() * rel_arc_end.x() + rel_arc_start.y() * rel_arc_end.y());
        if (arc.angle < 0.0)
            arc.angle += 2.0 * PI;
        if (clockwise)
            arc.angle -= 2.0 * PI;
    }

    const double travel_length = arc.travel_length();
    if (travel_length < 0.001)
        return;

    auto adjust_target = [this](const AxisCoords& target, const AxisCoords& prev_position) {
        AxisCoords ret = target;
        if (m_global_positioning_type == EPositioningType::Relative) {
            for (unsigned char a = X; a <= E; ++a) {
                ret[a] -= prev_position[a];
            }
        }
        else if (m_e_local_positioning_type == EPositioningType::Relative)
            ret[E] -= prev_position[E];

        // if (m_use_volumetric_e)
        //     ret[E] *= area_filament_cross_section;

        const double lengthsScaleFactor = (m_units == EUnits::Inches) ? double(INCHES_TO_MM) : 1.0;
        for (unsigned char a = X; a <= E; ++a) {
            ret[a] /= lengthsScaleFactor;
        }
        return ret;
    };

    // Orca: see m_smooth_arc. Other firmware splits an arc into segments it plans like any other moves.
    if (m_machine.is_bambu() && m_flavor != gcfKlipper) {
        const auto tangent = [clockwise](const Vec3d& radial) {
            return Vec3f(clockwise ? Vec3f(radial.y(), -radial.x(), 0.0f) : Vec3f(-radial.y(), radial.x(), 0.0f)).normalized();
        };
        m_smooth_arc = SmoothArc{ float(arc.start_radius()), tangent(rel_arc_start), tangent(rel_arc_end), true, false };
    }

    auto internal_only_g1_line = [this, &overhang_profile](const AxisCoords& target, bool has_z, const std::optional<float>& feedrate,
        const std::optional<float>& extrusion, double start_fraction, double end_fraction,
        const std::optional<unsigned int>& remaining_internal_g1_lines = std::nullopt) {
          std::array<std::optional<double>, 4> g1_axes = { target[X], target[Y], std::nullopt, std::nullopt };
          std::optional<double> g1_feedrate = std::nullopt;
          if (has_z)
              g1_axes[Z] = target[Z];
          if (extrusion.has_value())
              g1_axes[E] = target[E];
          if (feedrate.has_value())
              g1_feedrate = (double)*feedrate / MMMIN_TO_MMSEC;
          // Orca: Reuse the existing timing/geometry tessellation exactly. Each preview segment gets
          // its local maximum, including interior profile samples so narrow unsupported patches survive.
          // Interpolate boundary readings because profile spacing need not match firmware segmentation.
          const float fallback = m_overhang_percentage;
          if (const size_t samples = GCodeProcessorResult::overhang_cells(overhang_profile); samples >= 2) {
              const double last = double(samples - 1);
              const double begin = std::clamp(start_fraction, 0.0, 1.0) * last;
              const double end = std::clamp(end_fraction, 0.0, 1.0) * last;
              const auto at = [&overhang_profile](size_t i) { return GCodeProcessorResult::overhang_run(overhang_profile, i)->percentage; };
              // The cap stands for no lower edge within reach, not for a distance: between it and a measured sample, a
              // chord end reads the nearer of the two instead of a blend. A wall clamped at ten widths reads the same
              // cap, and stands for no one distance either.
              const auto interpolate = [&at, samples](double position) {
                  const size_t i = size_t(position);
                  const size_t next = std::min(i + 1, samples - 1);
                  const float here = at(i);
                  const float there = at(next);
                  if (here != there && std::max(here, there) >= MAX_OVERHANG_PERCENTAGE)
                      return position - double(i) < 0.5 ? here : there;
                  return here + float(position - i) * (there - here);
              };
              m_overhang_percentage = std::max(interpolate(begin), interpolate(end));
              // The interior samples from..to, a run at a time.
              const size_t from = size_t(std::ceil(begin));
              const size_t to   = size_t(end);
              for (auto run = GCodeProcessorResult::overhang_run(overhang_profile, from); from <= to; ++run) {
                  m_overhang_percentage = std::max(m_overhang_percentage, run->percentage);
                  if (run->end_cell > to)
                      break;
              }
          }
          if (m_smooth_arc)
              m_smooth_arc->last_chord = !remaining_internal_g1_lines.has_value();
          process_G1(g1_axes, g1_feedrate, G1DiscretizationOrigin::G2G3, remaining_internal_g1_lines);
          if (m_smooth_arc)
              m_smooth_arc->first_chord = false;
          m_overhang_percentage = fallback;
          // The profile is overhang metadata once it colours an extrusion of this arc that the result keeps.
          if (!overhang_profile.empty() && !m_result.moves.empty() && m_result.moves.back().gcode_id == m_line_id &&
              m_result.moves.back().type == EMoveType::Extrude)
              m_result.has_overhang_metadata = true;
    };

    if (m_flavor == gcfMarlinFirmware) {
        // calculate arc segments
        // reference:
        // Prusa-Firmware-Buddy\lib\Marlin\Marlin\src\gcode\motion\G2_G3.cpp - plan_arc()
        // https://github.com/prusa3d/Prusa-Firmware-Buddy-Private/blob/private/lib/Marlin/Marlin/src/gcode/motion/G2_G3.cpp

        static const float MAX_ARC_DEVIATION = 0.02f;
        static const float MIN_ARC_SEGMENTS_PER_SEC = 50;
        static const float MIN_ARC_SEGMENT_MM = 0.1f;
        static const float MAX_ARC_SEGMENT_MM = 2.0f;
        const float feedrate_mm_s = feedrate.has_value() ? *feedrate : m_feedrate;
        const float radius_mm = rel_center.norm();
        const float segment_mm = std::clamp(std::min(std::sqrt(8.0f * radius_mm * MAX_ARC_DEVIATION), feedrate_mm_s * (1.0f / MIN_ARC_SEGMENTS_PER_SEC)), MIN_ARC_SEGMENT_MM, MAX_ARC_SEGMENT_MM);
        const float flat_mm = radius_mm * std::abs(arc.angle);
        const size_t segments = std::max<size_t>(flat_mm / segment_mm + 0.8f, 1);

        AxisCoords prev_target = m_start_position;

        if (segments > 1) {
            const float inv_segments = 1.0f / static_cast<float>(segments);
            const float theta_per_segment = static_cast<float>(arc.angle) * inv_segments;
            const float cos_T = cos(theta_per_segment);
            const float sin_T = sin(theta_per_segment);
            const float z_per_segment = arc.delta_z() * inv_segments;
            const float extruder_per_segment = (extrusion.has_value()) ? *extrusion * inv_segments : 0.0f;

            static const size_t N_ARC_CORRECTION = 25;
            size_t arc_recalc_count = N_ARC_CORRECTION;

            Vec2f rvec(-rel_center.x(), -rel_center.y());
            AxisCoords arc_target = { 0.0f, 0.0f, m_start_position[Z], m_start_position[E] };
            for (size_t i = 1; i < segments; ++i) {
                if (--arc_recalc_count) {
                    // Apply vector rotation matrix to previous rvec.a / 1
                    const float r_new_Y = rvec.x() * sin_T + rvec.y() * cos_T;
                    rvec.x() = rvec.x() * cos_T - rvec.y() * sin_T;
                    rvec.y() = r_new_Y;
                }
                else {
                    arc_recalc_count = N_ARC_CORRECTION;
                    // Arc correction to radius vector. Computed only every N_ARC_CORRECTION increments.
                    // Compute exact location by applying transformation matrix from initial radius vector(=-offset).
                    // To reduce stuttering, the sin and cos could be computed at different times.
                    // For now, compute both at the same time.
                    const float Ti = i * theta_per_segment;
                    const float cos_Ti = cos(Ti);
                    const float sin_Ti = sin(Ti);
                    rvec.x() = -rel_center.x() * cos_Ti + rel_center.y() * sin_Ti;
                    rvec.y() = -rel_center.x() * sin_Ti - rel_center.y() * cos_Ti;
                }

                // Update arc_target location
                arc_target[X] = arc.center.x() + rvec.x();
                arc_target[Y] = arc.center.y() + rvec.y();
                arc_target[Z] += z_per_segment;
                arc_target[E] += extruder_per_segment;

                m_start_position = m_end_position; // this is required because we are skipping the call to process_gcode_line()
                internal_only_g1_line(adjust_target(arc_target, prev_target), z_per_segment != 0.0, (i == 1) ? feedrate : std::nullopt,
                    extrusion, double(i - 1) / segments, double(i) / segments, segments - i);
                prev_target = arc_target;
            }
        }

        // Ensure last segment arrives at target location.
        m_start_position = m_end_position; // this is required because we are skipping the call to process_gcode_line()
        internal_only_g1_line(adjust_target(end_position, prev_target), arc.delta_z() != 0.0, (segments == 1) ? feedrate : std::nullopt,
            extrusion, double(segments - 1) / segments, 1.0);
    }
    else {
        // calculate arc segments
        // reference:
        // Prusa-Firmware\Firmware\motion_control.cpp - mc_arc()
        // https://github.com/prusa3d/Prusa-Firmware/blob/MK3/Firmware/motion_control.cpp

        // segments count
#if 0
        static const double MM_PER_ARC_SEGMENT = 1.0;
        const size_t segments = std::max<size_t>(std::floor(travel_length / MM_PER_ARC_SEGMENT), 1);
#else
        static const double gcode_arc_tolerance = 0.0125;
        const size_t segments = Geometry::ArcWelder::arc_discretization_steps(arc.start_radius(), std::abs(arc.angle), gcode_arc_tolerance);
#endif

        const double inv_segment = 1.0 / double(segments);
        const double theta_per_segment = arc.angle * inv_segment;
        const double z_per_segment = arc.delta_z() * inv_segment;
        const double extruder_per_segment = (extrusion.has_value()) ? *extrusion * inv_segment : 0.0;
        const double sq_theta_per_segment = sqr(theta_per_segment);
        const double cos_T = 1.0 - 0.5 * sq_theta_per_segment;
        const double sin_T = theta_per_segment - sq_theta_per_segment * theta_per_segment / 6.0f;

        AxisCoords prev_target = m_start_position;
        AxisCoords arc_target;

        // Initialize the linear axis
        arc_target[Z] = m_start_position[Z];

        // Initialize the extruder axis
        arc_target[E] = m_start_position[E];

        static const size_t N_ARC_CORRECTION = 25;
        Vec3d curr_rel_arc_start = arc.relative_start();
        size_t count = N_ARC_CORRECTION;

        for (size_t i = 1; i < segments; ++i) {
            if (count-- == 0) {
                const double cos_Ti = ::cos(i * theta_per_segment);
                const double sin_Ti = ::sin(i * theta_per_segment);
                curr_rel_arc_start.x() = -double(rel_center.x()) * cos_Ti + double(rel_center.y()) * sin_Ti;
                curr_rel_arc_start.y() = -double(rel_center.x()) * sin_Ti - double(rel_center.y()) * cos_Ti;
                count = N_ARC_CORRECTION;
            }
            else {
                const float r_axisi = curr_rel_arc_start.x() * sin_T + curr_rel_arc_start.y() * cos_T;
                curr_rel_arc_start.x() = curr_rel_arc_start.x() * cos_T - curr_rel_arc_start.y() * sin_T;
                curr_rel_arc_start.y() = r_axisi;
            }

            // Update arc_target location
            arc_target[X] = arc.center.x() + curr_rel_arc_start.x();
            arc_target[Y] = arc.center.y() + curr_rel_arc_start.y();
            arc_target[Z] += z_per_segment;
            arc_target[E] += extruder_per_segment;

            m_start_position = m_end_position; // this is required because we are skipping the call to process_gcode_line()
            internal_only_g1_line(adjust_target(arc_target, prev_target), z_per_segment != 0.0, (i == 1) ? feedrate : std::nullopt,
                extrusion, double(i - 1) / segments, double(i) / segments, segments - i);
            prev_target = arc_target;
        }

        // Ensure last segment arrives at target location.
        m_start_position = m_end_position; // this is required because we are skipping the call to process_gcode_line()
        internal_only_g1_line(adjust_target(end_position, prev_target), arc.delta_z() != 0.0, (segments == 1) ? feedrate : std::nullopt,
            extrusion, double(segments - 1) / segments, 1.0);
    }

    m_smooth_arc.reset();

    // Internal linearized arc segments inherit the arc's starting certainty.
    // Only the original absolute command may establish a newly known endpoint.
    update_position_known_from_move(line);
}

//BBS
void GCodeProcessor::process_G4(const GCodeReader::GCodeLine& line)
{
    float value_s = 0.0;
    float value_p = 0.0;
    if (line.has_value('S', value_s) || line.has_value('P', value_p)) {
        value_s += value_p * 0.001;
        simulate_st_synchronize(value_s);
    }
}

//BBS
void GCodeProcessor::process_G29(const GCodeReader::GCodeLine& line)
{
    // Firmware may split one bed-leveling sequence across multiple G29 subcommands.
    constexpr float g29_time = 260.0f;
    const bool should_add_time = !m_machine.is_bambu() || m_measure_g29_time;
    if (should_add_time && !m_g29_time_added) {
        simulate_st_synchronize(g29_time);
        m_g29_time_added = true;
    }
}

void GCodeProcessor::process_G10(const GCodeReader::GCodeLine& line)
{
    // Orca: RepRapFirmware's G10 with parameters sets tool temperatures, offsets or workplaces, only a bare G10 retracts
    if (m_flavor == gcfRepRapFirmware &&
        (line.has('P') || line.has('R') || line.has('S') || line.has('L') || line.has_x() || line.has_y() || line.has_z())) {
        float new_temp;
        if (line.has_value('S', new_temp)) {
            float tool;
            const int filament_id = line.has_value('P', tool) ? static_cast<int>(tool) : get_filament_id();
            // Orca: RRF turns a heater off with a negative temperature
            if (filament_id >= 0 && filament_id < static_cast<int>(m_extruder_temps.size()))
                m_extruder_temps[filament_id] = std::max(new_temp, 0.f);
        }
        return;
    }

    // Emulate G1 retract, decrement G1 count as it's will be incremented in process_G1, but it's fake G1
    GCodeReader::GCodeLine g10;
    g10.set(Axis::E, -this->m_parser.config().retraction_length.get_at(m_extruder_id));
    g10.set(Axis::F,  this->m_parser.config().retraction_speed.get_at(m_extruder_id) * 60);
    //Orca: Firmware retract emulation must not change the modal G1 feedrate.
    const float feedrate = m_feedrate;
    --m_g1_line_id;
    process_G1(g10);
    m_feedrate = feedrate;
}

void GCodeProcessor::process_G11(const GCodeReader::GCodeLine& line)
{
    // Emulate G1 unretract, decrement G1 count as it's will be incremented in process_G1, but it's fake G1
    GCodeReader::GCodeLine g11;
    g11.set(Axis::E, this->m_parser.config().retraction_length.get_at(m_extruder_id) + this->m_parser.config().retract_restart_extra.get_at(m_extruder_id));
    g11.set(Axis::F, this->m_parser.config().deretraction_speed.get_at(m_extruder_id) * 60);
    // Orca: Firmware unretract emulation must not change the modal G1 feedrate.
    const float feedrate = m_feedrate;
    --m_g1_line_id;
    process_G1(g11);
    m_feedrate = feedrate;
}

void GCodeProcessor::process_G20(const GCodeReader::GCodeLine& line)
{
    m_units = EUnits::Inches;
}

void GCodeProcessor::process_G21(const GCodeReader::GCodeLine& line)
{
    m_units = EUnits::Millimeters;
}

void GCodeProcessor::process_G22(const GCodeReader::GCodeLine& line)
{
    // stores retract move
    store_move_vertex(EMoveType::Retract);
}

void GCodeProcessor::process_G23(const GCodeReader::GCodeLine& line)
{
    // stores unretract move
    store_move_vertex(EMoveType::Unretract);
}

static std::array<bool, 3> g28_homed_axes(const GCodeReader::GCodeLine &line)
{
    std::array<bool, 3> homed { false, false, false };
    std::string_view raw = line.raw();
    const size_t command_end = raw.find_first_of(" \t;");
    size_t pos = command_end == std::string_view::npos ? raw.size() : command_end;

    while (pos < raw.size()) {
        pos = raw.find_first_not_of(" \t", pos);
        if (pos == std::string_view::npos || raw[pos] == ';')
            break;
        const size_t end = raw.find_first_of(" \t;", pos);
        const std::string_view word = raw.substr(pos, end == std::string_view::npos ? raw.size() - pos : end - pos);

        const bool compact_axes = !word.empty() && std::all_of(word.begin(), word.end(), [](const char c) {
            const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return upper == 'X' || upper == 'Y' || upper == 'Z';
        });
        if (compact_axes) {
            for (const char c : word)
                homed[static_cast<size_t>(std::toupper(static_cast<unsigned char>(c)) - 'X')] = true;
        } else if (!word.empty()) {
            const char axis = static_cast<char>(std::toupper(static_cast<unsigned char>(word.front())));
            const bool numeric_axis_word = word.size() > 1 &&
                (std::isdigit(static_cast<unsigned char>(word[1])) || word[1] == '+' || word[1] == '-' || word[1] == '.');
            if (axis >= 'X' && axis <= 'Z' && numeric_axis_word)
                homed[static_cast<size_t>(axis - 'X')] = true;
        }

        if (end == std::string_view::npos || raw[end] == ';')
            break;
        pos = end;
    }
    return homed;
}

void GCodeProcessor::process_G28(const GCodeReader::GCodeLine& line)
{
    std::string_view cmd = line.cmd();
    std::string new_line_raw = { cmd.data(), cmd.size() };
    const std::array<bool, 3> homed = g28_homed_axes(line);
    const bool found = std::any_of(homed.begin(), homed.end(), [](const bool value) { return value; });
    if (homed[X]) {
        new_line_raw += " X0";
    }
    if (homed[Y]) {
        new_line_raw += " Y0";
    }
    if (homed[Z]) {
        new_line_raw += " Z0";
    }
    if (!found)
        new_line_raw += " X0  Y0  Z0";

    GCodeReader::GCodeLine new_gline;
    GCodeReader reader;
    reader.parse_line(new_line_raw, [&](GCodeReader& reader, const GCodeReader::GCodeLine& gline) { new_gline = gline; });
    m_processing_homing_move = true;
    process_G1(new_gline);
    m_processing_homing_move = false;

    // G28's physical endpoint is printer-specific even though the preview uses
    // zero. Wait for a subsequent explicit absolute coordinate before checking
    // a path from any homed axis.
    for (unsigned char axis = X; axis <= Z; ++axis) {
        if (!found || homed[axis]) {
            m_axis_position_known[axis] = false;
            m_axis_origin_known[axis] = true;
        }
    }
}

void GCodeProcessor::process_G90(const GCodeReader::GCodeLine& line)
{
    m_global_positioning_type = EPositioningType::Absolute;
}

void GCodeProcessor::process_G91(const GCodeReader::GCodeLine& line)
{
    m_global_positioning_type = EPositioningType::Relative;
}

void GCodeProcessor::process_G92(const GCodeReader::GCodeLine& line)
{
    float lengths_scale_factor = (m_units == EUnits::Inches) ? INCHES_TO_MM : 1.0f;
    bool any_found = false;

    if (line.has_x()) {
        m_axis_origin_known[X] = m_axis_position_known[X];
        m_origin[X] = m_end_position[X] - line.x() * lengths_scale_factor;
        any_found = true;
    }

    if (line.has_y()) {
        m_axis_origin_known[Y] = m_axis_position_known[Y];
        m_origin[Y] = m_end_position[Y] - line.y() * lengths_scale_factor;
        any_found = true;
    }

    if (line.has_z()) {
        m_axis_origin_known[Z] = m_axis_position_known[Z];
        m_origin[Z] = m_end_position[Z] - line.z() * lengths_scale_factor;
        any_found = true;
        // Belt only: the start G-code's purge-blob advance + G92 Z0 resets leave a constant
        // machine-Z origin offset here; the designed-view back-transform subtracts it so
        // toolpaths map to the model's belt coordinate (gcode Z). Gated on belt_tilt_angle
        // (set from the belt header, parsed before the body) so non-belt G-code processing
        // is byte-identical — no unconditional work on the shared path.
        if (m_result.belt_tilt_angle != 0.f)
            m_result.belt_z_origin = m_origin[Z];
    }

    if (line.has_e()) {
        // extruder coordinate can grow to the point where its float representation does not allow for proper addition with small increments,
        // we set the value taken from the G92 line as the new current position for it
        m_end_position[E] = line.e() * lengths_scale_factor;
        any_found = true;
    }
    else
        simulate_st_synchronize();

    if (!any_found && !line.has_unknown_axis()) {
        // The G92 may be called for axes that PrusaSlicer does not recognize, for example see GH issue #3510,
        // where G92 A0 B0 is called although the extruder axis is till E.
        for (unsigned char a = X; a <= E; ++a) {
            if (a <= Z)
                m_axis_origin_known[a] = m_axis_position_known[a];
            m_origin[a] = m_end_position[a];
        }
    }
}

void GCodeProcessor::process_M1(const GCodeReader::GCodeLine& line)
{
    simulate_st_synchronize();
}

void GCodeProcessor::process_M82(const GCodeReader::GCodeLine& line)
{
    m_e_local_positioning_type = EPositioningType::Absolute;
}

void GCodeProcessor::process_M83(const GCodeReader::GCodeLine& line)
{
    m_e_local_positioning_type = EPositioningType::Relative;
}

void GCodeProcessor::process_M104(const GCodeReader::GCodeLine& line)
{
    float new_temp;
    if (line.has_value('S', new_temp))
        set_nozzle_temperature(line, new_temp);
}

void GCodeProcessor::set_nozzle_temperature(const GCodeReader::GCodeLine& line, float temperature)
{
    const int filament_id = get_filament_id();
    float     tool;
    // Bambu firmware numbers its physical extruders and IDEX printers their heads, so T is not read there.
    if (m_machine.is_bambu() || m_is_imex || !line.has_value('T', tool) ||
        static_cast<int>(tool) == (m_selected_tool >= 0 ? m_selected_tool : filament_id)) {
        m_extruder_temps[filament_id] = temperature;
        return;
    }
    // Another tool: it heats the filament of the same number, if there is one.
    if (tool >= 0.f && static_cast<size_t>(tool) < m_extruder_temps.size())
        m_extruder_temps[static_cast<size_t>(tool)] = temperature;
}

void GCodeProcessor::process_VM104(const GCodeReader::GCodeLine& line)
{
    process_M104(line);
}

void GCodeProcessor::process_M106(const GCodeReader::GCodeLine& line)
{
    //BBS: for Bambu machine ,we both use M106 P1 and M106 to indicate the part cooling fan
    //So we must not ignore M106 P1
    if (!line.has('P') || (line.has('P') && line.p() == 1.0f)) {
        // The absence of P means the print cooling fan, so ignore anything else.
        float new_fan_speed;
        if (line.has_value('S', new_fan_speed))
            m_fan_speed = (100.0f / 255.0f) * new_fan_speed;
        else
            m_fan_speed = 100.0f;
    }
}

// ORCA: Add Pressure Advance visualization support
void GCodeProcessor::process_M900(const GCodeReader::GCodeLine &line)
{
    float pa_value = m_pressure_advance;
    line.has_value('K', pa_value);
    m_pressure_advance = std::max(0.0f, pa_value);
    // BOOST_LOG_TRIVIAL(debug) << "M900 command: PA set to " << m_pressure_advance;
}

void GCodeProcessor::process_M572(const GCodeReader::GCodeLine &line)
{
    float pa_value = m_pressure_advance;
    line.has_value('S', pa_value);
    m_pressure_advance = std::max(0.0f, pa_value);
    // BOOST_LOG_TRIVIAL(debug) << "M572 command: PA set to " << m_pressure_advance;
}

void GCodeProcessor::process_SET_PRESSURE_ADVANCE(const GCodeReader::GCodeLine& line)
{
    static const std::regex regex(R"(SET_PRESSURE_ADVANCE\s+(?:.*\s+)?ADVANCE\s*=\s*([\d.]+))");
    std::smatch matches;

    if (std::regex_search(line.raw(), matches, regex) && matches.size() > 1) {
        float pa_value = 0;
        try {
            pa_value = std::stof(matches[1].str());
        } catch (...) {}
        m_pressure_advance = std::max(0.0f, pa_value);
    }
}

// Value of a Klipper "KEY=value" parameter, or the fallback when the line has none.
static std::string klipper_param(const std::string& raw, const char* key, const std::string& fallback)
{
    // Klipper cuts the line at the first ';' before it reads the parameters.
    const std::string command = raw.substr(0, raw.find(';'));
    const std::regex regex(std::string(R"((?:^|\s))") + key + R"(\s*=\s*(\S+))", std::regex::icase);
    std::smatch matches;
    return std::regex_search(command, matches, regex) && matches.size() > 1 ? matches[1].str() : fallback;
}

void GCodeProcessor::process_SAVE_GCODE_STATE(const GCodeReader::GCodeLine& line)
{
    KlipperGCodeState& state = m_klipper_gcode_states[klipper_param(line.raw(), "NAME", "default")];
    state.origin                   = m_origin;
    state.axis_origin_known        = m_axis_origin_known;
    state.position                 = m_end_position;
    state.axis_position_known      = m_axis_position_known;
    state.e_position               = m_end_position[E];
    state.global_positioning_type  = m_global_positioning_type;
    state.e_local_positioning_type = m_e_local_positioning_type;
    state.feedrate                 = m_feedrate;
}

void GCodeProcessor::process_RESTORE_GCODE_STATE(const GCodeReader::GCodeLine& line)
{
    // Klipper reports an error for an unknown name and changes nothing.
    const auto it = m_klipper_gcode_states.find(klipper_param(line.raw(), "NAME", "default"));
    if (it == m_klipper_gcode_states.end())
        return;

    const KlipperGCodeState& state = it->second;
    // Klipper restores the G92 offsets, so later moves use the coordinates in force at save time.
    for (unsigned char a = X; a <= Z; ++a)
        m_origin[a] = state.origin[a];
    m_axis_origin_known = state.axis_origin_known;

    // MOVE=1 travels back to the saved position, at MOVE_SPEED (mm/s) or the restored speed.
    if (klipper_param(line.raw(), "MOVE", "0") != "0") {
        float speed = state.feedrate;
        try {
            const float move_speed = std::stof(klipper_param(line.raw(), "MOVE_SPEED", ""));
            if (std::isfinite(move_speed) && move_speed > 0.0f)
                speed = move_speed;
        } catch (const std::exception&) {
            // No usable MOVE_SPEED: keep the restored speed.
        }
        m_global_positioning_type = EPositioningType::Absolute;
        // Decrement the G1 count, as process_G1() increments it and this travel is not a G1 line.
        --m_g1_line_id;
        process_G1({ double(state.position[X]) - m_origin[X], double(state.position[Y]) - m_origin[Y],
                     double(state.position[Z]) - m_origin[Z], std::nullopt },
                   double(speed) / MMMIN_TO_MMSEC);
        m_axis_position_known = state.axis_position_known;
    }

    m_global_positioning_type  = state.global_positioning_type;
    m_e_local_positioning_type = state.e_local_positioning_type;
    m_feedrate                 = state.feedrate;
    // Klipper keeps the extruder where it is and shifts the E offset, so the G-code E value
    // reads as it did at save time.
    m_origin[E]       = state.origin[E];
    m_end_position[E] = state.e_position;
}

void GCodeProcessor::process_M107(const GCodeReader::GCodeLine& line)
{
    m_fan_speed = 0.0f;
}

void GCodeProcessor::process_M108(const GCodeReader::GCodeLine& line)
{
    // These M-codes are used by Sailfish to change active tool.
    // They have to be processed otherwise toolchanges will be unrecognised

    if (m_flavor != gcfSailfish)
        return;

    std::string cmd = line.raw();
    size_t pos = cmd.find("T");
    if (pos != std::string::npos)
        process_T(cmd.substr(pos));
}

void GCodeProcessor::process_M109(const GCodeReader::GCodeLine& line)
{
    if (m_flavor == gcfKlipper)
        simulate_st_synchronize();
    float new_temp;
    if (line.has_value('R', new_temp) || line.has_value('S', new_temp))
        set_nozzle_temperature(line, new_temp);
}

void GCodeProcessor::process_VM109(const GCodeReader::GCodeLine& line)
{
    process_M109(line);
}

void GCodeProcessor::process_M132(const GCodeReader::GCodeLine& line)
{
    // This command is used by Makerbot to load the current home position from EEPROM
    // see: https://github.com/makerbot/s3g/blob/master/doc/GCodeProtocol.md

    if (line.has('X'))
        m_origin[X] = 0.0f;

    if (line.has('Y'))
        m_origin[Y] = 0.0f;

    if (line.has('Z'))
        m_origin[Z] = 0.0f;

    if (line.has('E'))
        m_origin[E] = 0.0f;
}

void GCodeProcessor::process_M135(const GCodeReader::GCodeLine& line)
{
    // These M-codes are used by MakerWare to change active tool.
    // They have to be processed otherwise toolchanges will be unrecognised

    if (m_flavor != gcfMakerWare)
        return;

    std::string cmd = line.raw();
    size_t pos = cmd.find("T");
    if (pos != std::string::npos)
        process_T(cmd.substr(pos));
}

void GCodeProcessor::process_M140(const GCodeReader::GCodeLine& line)
{
    float new_temp;
    if (line.has_value('S', new_temp))
        m_highest_bed_temp = m_highest_bed_temp < (int)new_temp ? (int)new_temp : m_highest_bed_temp;
}

void GCodeProcessor::process_M190(const GCodeReader::GCodeLine& line)
{
    if (m_flavor == gcfKlipper)
        simulate_st_synchronize();
    float new_temp;
    if (line.has_value('S', new_temp))
        m_highest_bed_temp = m_highest_bed_temp < (int)new_temp ? (int)new_temp : m_highest_bed_temp;
}

void GCodeProcessor::process_M191(const GCodeReader::GCodeLine& line)
{
    float chamber_temp = 0;
    const float wait_chamber_temp_time = 720.0;
    // BBS: when chamber_temp>40,caculate time required for heating
    if (line.has_value('S', chamber_temp) && chamber_temp > 40)
        simulate_st_synchronize(wait_chamber_temp_time);
}


void GCodeProcessor::process_M201(const GCodeReader::GCodeLine& line)
{
    // see http://reprap.org/wiki/G-code#M201:_Set_max_printing_acceleration
    float factor = ((m_flavor != gcfRepRapSprinter && m_flavor != gcfRepRapFirmware) && m_units == EUnits::Inches) ? INCHES_TO_MM : 1.0f;

    // The arrays are slot-major ([slot*2 + mode]); a firmware M201 changes the machine's live
    // limits globally, so write the value into EVERY slot's mode entry. Orca: covering every slot
    // (not a partial range) keeps the per-slot reads in lockstep with the mode-only reads they
    // replaced. Per-mode gating unchanged: Stealth entries only once envelope processing is on.
    auto set_all_slots = [](ConfigOptionFloats &option, size_t mode, float value) {
        for (size_t slot_base = 0; slot_base < option.size(); slot_base += 2)
            set_option_value(option, slot_base + mode, value);
    };
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        if (static_cast<PrintEstimatedStatistics::ETimeMode>(i) == PrintEstimatedStatistics::ETimeMode::Normal || m_time_processor.machine_envelope_processing_enabled) {
            if (line.has_x()) set_all_slots(m_time_processor.machine_limits.machine_max_acceleration_x, i, line.x() * factor);

            if (line.has_y()) set_all_slots(m_time_processor.machine_limits.machine_max_acceleration_y, i, line.y() * factor);

            if (line.has_z()) set_all_slots(m_time_processor.machine_limits.machine_max_acceleration_z, i, line.z() * factor);

            if (line.has_e()) set_all_slots(m_time_processor.machine_limits.machine_max_acceleration_e, i, line.e() * factor);
        }
    }
}

void GCodeProcessor::process_M203(const GCodeReader::GCodeLine& line)
{
    // see http://reprap.org/wiki/G-code#M203:_Set_maximum_feedrate
    if (m_flavor == gcfRepetier)
        return;

    // see http://reprap.org/wiki/G-code#M203:_Set_maximum_feedrate
    // http://smoothieware.org/supported-g-codes
    float factor = (m_flavor == gcfMarlinLegacy || m_flavor == gcfMarlinFirmware || m_flavor == gcfSmoothie || m_flavor == gcfKlipper) ? 1.0f : MMMIN_TO_MMSEC;

    // Slot-major arrays; a firmware M203 changes the live limits globally — write every slot's
    // mode entry (see process_M201). Per-mode gating unchanged.
    auto set_all_slots = [](ConfigOptionFloats &option, size_t mode, float value) {
        for (size_t slot_base = 0; slot_base < option.size(); slot_base += 2)
            set_option_value(option, slot_base + mode, value);
    };
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        if (static_cast<PrintEstimatedStatistics::ETimeMode>(i) == PrintEstimatedStatistics::ETimeMode::Normal || m_time_processor.machine_envelope_processing_enabled) {
            if (line.has_x())
                set_all_slots(m_time_processor.machine_limits.machine_max_speed_x, i, line.x() * factor);

            if (line.has_y())
                set_all_slots(m_time_processor.machine_limits.machine_max_speed_y, i, line.y() * factor);

            if (line.has_z())
                set_all_slots(m_time_processor.machine_limits.machine_max_speed_z, i, line.z() * factor);

            if (line.has_e())
                set_all_slots(m_time_processor.machine_limits.machine_max_speed_e, i, line.e() * factor);
        }
    }
}

void GCodeProcessor::process_M204(const GCodeReader::GCodeLine& line)
{
    float value;
    if (m_flavor == gcfKlipper) {
        if (!line.has_value('S', value)) {
            float travel;
            if (!line.has_value('P', value) || !line.has_value('T', travel))
                return;
            value = std::min(value, travel);
        }
        // Klipper replaces its single live max_accel for print and travel; the profile-clamping
        // setters would diverge from the firmware when custom G-code raises the limit.
        if (value > 0.0f) {
            for (auto& machine : m_time_processor.machines)
                machine.acceleration = machine.travel_acceleration = value;
        }
        return;
    }
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        if (static_cast<PrintEstimatedStatistics::ETimeMode>(i) == PrintEstimatedStatistics::ETimeMode::Normal ||
            m_time_processor.machine_envelope_processing_enabled) {
            if (line.has_value('S', value)) {
                // Legacy acceleration format. This format is used by the legacy Marlin, MK2 or MK3 firmware
                // It is also generated by PrusaSlicer to control acceleration per extrusion type
                // (perimeters, first layer etc) when 'Marlin (legacy)' flavor is used.
                set_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
                set_travel_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
                if (line.has_value('T', value))
                    set_retract_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
            }
            else {
                // New acceleration format, compatible with the upstream Marlin.
                if (line.has_value('P', value))
                    set_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
                if (line.has_value('R', value))
                    set_retract_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
                if (line.has_value('T', value))
                    // Interpret the T value as the travel acceleration in the new Marlin format.
                    set_travel_acceleration(static_cast<PrintEstimatedStatistics::ETimeMode>(i), value);
            }
        }
    }
}

void GCodeProcessor::process_M205(const GCodeReader::GCodeLine& line)
{
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        if (static_cast<PrintEstimatedStatistics::ETimeMode>(i) == PrintEstimatedStatistics::ETimeMode::Normal ||
            m_time_processor.machine_envelope_processing_enabled) {
            if (line.has_x()) {
                float max_jerk = line.x();
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_x, i, max_jerk);
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_y, i, max_jerk);
            }

            if (line.has_y())
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_y, i, line.y());

            if (line.has_z())
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_z, i, line.z());

            if (line.has_e())
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_e, i, line.e());

            float value;
            if (line.has_value('S', value))
                set_option_value(m_time_processor.machine_limits.machine_min_extruding_rate, i, value);

            if (line.has_value('T', value))
                set_option_value(m_time_processor.machine_limits.machine_min_travel_rate, i, value);

            if (line.has_value('J', value))
                set_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, i, value);
        }
    }
}

void GCodeProcessor::process_SET_VELOCITY_LIMIT(const GCodeReader::GCodeLine& line)
{
    static const std::regex parameter_pattern(
        R"(\s(VELOCITY|ACCEL|ACCEL_TO_DECEL|SQUARE_CORNER_VELOCITY|MINIMUM_CRUISE_RATIO)\s*=\s*([+]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)(?=\s|;|$))",
        std::regex::icase);
    const std::string command = line.raw().substr(0, line.raw().find(';'));
    std::vector<std::pair<std::string, float>> parameters;
    for (std::sregex_iterator it(command.begin(), command.end(), parameter_pattern), end; it != end; ++it) {
        float value;
        try {
            value = std::stof((*it)[2].str());
        } catch (const std::exception&) {
            continue;
        }
        if (std::isfinite(value))
            parameters.emplace_back(boost::to_upper_copy((*it)[1].str()), value);
    }
    // Klipper 0.13 converts ACCEL_TO_DECEL only when the line has no MINIMUM_CRUISE_RATIO, and later
    // releases ignore it, so a line carrying both (as Orca writes) is planned with the cruise ratio.
    const bool has_cruise_ratio = std::any_of(parameters.begin(), parameters.end(),
        [](const auto& parameter) { return parameter.first == "MINIMUM_CRUISE_RATIO" && parameter.second >= 0.0f && parameter.second < 1.0f; });
    for (const auto& [name, value] : parameters) {
        for (size_t i = 0; i < m_time_processor.machines.size(); ++i) {
            TimeMachine& machine = m_time_processor.machines[i];
            // Klipper replaces its single live max_accel for print and travel; the profile-clamping
            // setters would diverge from the firmware when custom G-code raises the limit.
            if (name == "ACCEL" && value > 0.0f)
                machine.acceleration = machine.travel_acceleration = value;
            else if (name == "MINIMUM_CRUISE_RATIO" && value >= 0.0f && value < 1.0f) {
                if (machine.klipper_queue_priming && machine.requested_accel_to_decel >= 0.0f)
                    machine.klipper_junction_flush -= 1.0f;
                machine.minimum_cruise_ratio = value;
                machine.requested_accel_to_decel = -1.0f;
            } else if (name == "ACCEL_TO_DECEL" && value > 0.0f && !has_cruise_ratio) {
                if (machine.klipper_queue_priming && machine.requested_accel_to_decel < 0.0f)
                    machine.klipper_junction_flush += 1.0f;
                machine.requested_accel_to_decel = value;
            } else if (name == "SQUARE_CORNER_VELOCITY" && value >= 0.0f) {
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_x, i, value);
                set_option_value(m_time_processor.machine_limits.machine_max_jerk_y, i, value);
            } else if (name == "VELOCITY" && value > 0.0f) {
                set_option_value(m_time_processor.machine_limits.machine_max_speed_x, i, value);
                set_option_value(m_time_processor.machine_limits.machine_max_speed_y, i, value);
            }
        }
    }
}

void GCodeProcessor::process_M221(const GCodeReader::GCodeLine& line)
{
    float value_s;
    float value_t;
    if (line.has_value('S', value_s) && !line.has_value('T', value_t)) {
        value_s *= 0.01f;
        for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
            m_time_processor.machines[i].extrude_factor_override_percentage = value_s;
        }
    }
}

void GCodeProcessor::process_M622(const GCodeReader::GCodeLine& line)
{
    float value_j;
    if(line.has_value('J',value_j)){
        int interger_j = (int)(std::round(value_j));
        if(interger_j == 1 && !m_measure_g29_time)
            m_measure_g29_time = true;
    }

}

void GCodeProcessor::process_M623(const GCodeReader::GCodeLine& line)
{
    if(m_measure_g29_time)
        m_measure_g29_time = false;
}


void GCodeProcessor::process_M400(const GCodeReader::GCodeLine& line)
{
    float value_s = 0.0;
    float value_p = 0.0;
    const bool has_delay = line.has_value('S', value_s) || line.has_value('P', value_p);
    if (m_flavor != gcfKlipper && !has_delay)
        return;
    value_s += value_p * 0.001;
    // Skip post-print end-gcode dwells so they don't inflate the M73 estimate (see
    // m_skip_end_gcode_delays). Only omits dwell time — no state is updated here.
    if (m_skip_end_gcode_delays && has_delay)
        return;
    simulate_st_synchronize(value_s);
}

void GCodeProcessor::process_M401(const GCodeReader::GCodeLine& line)
{
    if (m_flavor != gcfRepetier)
        return;

    for (unsigned char a = 0; a <= 3; ++a) {
        m_cached_position.position[a] = m_start_position[a];
    }
    m_cached_position.feedrate = m_feedrate;
}

void GCodeProcessor::process_M402(const GCodeReader::GCodeLine& line)
{
    if (m_flavor != gcfRepetier)
        return;

    // see for reference:
    // https://github.com/repetier/Repetier-Firmware/blob/master/src/ArduinoAVR/Repetier/Printer.cpp
    // void Printer::GoToMemoryPosition(bool x, bool y, bool z, bool e, float feed)

    bool has_xyz = !(line.has('X') || line.has('Y') || line.has('Z'));

    float p = FLT_MAX;
    for (unsigned char a = X; a <= Z; ++a) {
        if (has_xyz || line.has(a)) {
            p = m_cached_position.position[a];
            if (p != FLT_MAX)
                m_start_position[a] = p;
        }
    }

    p = m_cached_position.position[E];
    if (p != FLT_MAX)
        m_start_position[E] = p;

    p = FLT_MAX;
    if (!line.has_value(4, p))
        p = m_cached_position.feedrate;

    if (p != FLT_MAX)
        m_feedrate = p;
}

void GCodeProcessor::process_M566(const GCodeReader::GCodeLine& line)
{
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        if (line.has_x())
            set_option_value(m_time_processor.machine_limits.machine_max_jerk_x, i, line.x() * MMMIN_TO_MMSEC);

        if (line.has_y())
            set_option_value(m_time_processor.machine_limits.machine_max_jerk_y, i, line.y() * MMMIN_TO_MMSEC);

        if (line.has_z())
            set_option_value(m_time_processor.machine_limits.machine_max_jerk_z, i, line.z() * MMMIN_TO_MMSEC);

        if (line.has_e())
            set_option_value(m_time_processor.machine_limits.machine_max_jerk_e, i, line.e() * MMMIN_TO_MMSEC);
    }
}

void GCodeProcessor::process_M702(const GCodeReader::GCodeLine& line)
{
    int filament_id = get_filament_id();
    if (line.has('C')) {
        // MK3 MMU2 specific M code:
        // M702 C is expected to be sent by the custom end G-code when finalizing a print.
        // The MK3 unit shall unload and park the active filament into the MMU2 unit.
        m_time_processor.extruder_unloaded = true;
        const float unload_time = get_filament_unload_time(filament_id);
        if (filament_id >= 0) {
            m_result.lock();
            m_result.print_statistics.unload_time_per_filament[static_cast<size_t>(filament_id)] += unload_time;
            m_result.unlock();
        }
        simulate_st_synchronize(unload_time);
    }
}


void GCodeProcessor::process_SYNC(const GCodeReader::GCodeLine& line)
{
    float time = 0;
    if (line.has_value('T', time) ) {
        simulate_st_synchronize(time);
    }
}


void GCodeProcessor::process_T(const GCodeReader::GCodeLine& line)
{
    // parse the H<nozzle> logical-nozzle id off the T line. H2C's change_filament template emits
    // `T<fil> H<nozzle>`; the single-nozzle fleet emits a bare `T<fil>` (H absent → -1 → byte-inert
    // via the self-gate).
    int   nozzle_id = -1;
    float nozzle_val = 0.f;
    if (line.has_value('H', nozzle_val))
        nozzle_id = static_cast<int>(nozzle_val);
    process_T(line.cmd(), nozzle_id);
}

void GCodeProcessor::process_M1020(const GCodeReader::GCodeLine &line)
{
    int curr_filament_id = get_filament_id(false);
    int curr_extruder_id = get_extruder_id(false);
    if (line.raw().length() > 5) {
        std::string filament_id_str = line.raw().substr(7);
        if (filament_id_str.empty())
            return;

        int eid = 0;
        eid = std::stoi(filament_id_str);
        if (eid < 0 || eid > 254) {
            // M1020-1 is a valid gcode line for RepRap Firmwares (used to deselects all tools)
            if ((m_flavor != gcfRepRapFirmware && m_flavor != gcfRepRapSprinter) || eid != -1)
                BOOST_LOG_TRIVIAL(error) << "Invalid M1020 command (" << line.raw() << ").";
        }
        else {
            if (eid >= m_result.filaments_count) {
                BOOST_LOG_TRIVIAL(error) << "Invalid M1020 command (" << line.raw() << ").";
                return;
            }
            // carry the H<nozzle> logical-nozzle id. process_filament_change(int,int) self-gates back
            // to the single-arg model for the single-nozzle fleet, so this is byte-inert for them.
            int   nozzle_id = -1;
            float nozzle_val = 0.f;
            if (line.has_value('H', nozzle_val))
                nozzle_id = static_cast<int>(nozzle_val);
            process_filament_change(eid, nozzle_id);
        }
    }
}

void GCodeProcessor::process_T(const std::string_view command)
{
    // the no-nozzle-context callers (custom-gcode tool-change strings, color-print T parsing) route
    // through the H-less variant; -1 keeps the richer model on its filament-first nozzle fallback.
    process_T(command, -1);
}

void GCodeProcessor::process_T(const std::string_view command, int nozzle_id)
{
    unsigned int eid = 0;
    auto         ret          = std::from_chars(command.data() + 1, command.data()+command.size(), eid);
    if (std::errc::invalid_argument == ret.ec)
        return;

    int curr_filament_id = get_filament_id(false);
    int curr_extruder_id = get_extruder_id(false);
    //TODO: multi switch
    if (command.length() > 1) {
        if (eid < 0 || eid > 254) {
            //BBS: T255, T1000 and T1100 is used as special command for BBL machine and does not cost time. return directly
            // Orca: T1001 (hotend-type detection) and T65535/T65279 (AMS unload virtual-tool selects, paired with
            // M620/M621 S65535/S65279) are firmware opcodes emitted verbatim by BBL machine start/end g-code, not
            // real tool changes - whitelist them so the time estimator stops flagging these valid lines.
            if ((m_flavor == gcfMarlinLegacy || m_flavor == gcfMarlinFirmware) && (command == "Tx" || command == "Tc" || command == "T?" ||
                 eid == 1000 || eid == 1100 || eid == 255 || eid == 1001 || eid == 65279 || eid == 65535))
                return;

            // T-1 is a valid gcode line for RepRap Firmwares (used to deselects all tools)
            if ((m_flavor != gcfRepRapFirmware && m_flavor != gcfRepRapSprinter) || eid != -1)
                BOOST_LOG_TRIVIAL(error) << "Invalid T command (" << command << ").";
        }
        else {
            m_selected_tool = static_cast<int>(eid);
            if (eid >= m_result.filaments_count) {
                BOOST_LOG_TRIVIAL(error) << "Invalid T command (" << command << ").";
                return;
            }
            // process_filament_change(int,int) self-gates back to the single-arg model for the
            // single-nozzle fleet, so this call is byte-inert for X1/P1/A1/H2S/A2L.
            process_filament_change(eid, nozzle_id);
        }
    }
}


void GCodeProcessor::init_filament_maps_and_nozzle_type_when_import_only_gcode()
{
    if (m_filament_maps.empty()) {
        m_filament_maps.assign((int) EnforcerBlockerType::ExtruderMax, 1);
    }
    if (m_result.nozzle_type.empty()) {
        m_result.nozzle_type.assign((int) EnforcerBlockerType::ExtruderMax, NozzleType::ntUndefine);
    }
}

// Surface a per-filament nozzle grouping onto m_result when reprocessing an already-generated g-code
// (from-previous reload / imported g-code) — process_file does not otherwise rebuild it, so the
// multi-nozzle device GUI would find nozzle_group_result == NULL and the rack print-dispatch mapping
// request fails with code -1. Only invoked from the DynamicPrintConfig apply_config (the reprocess /
// import path); the normal streaming export keeps handing the live grouping over separately.
void GCodeProcessor::ensure_nozzle_group_result(int min_filament_count, const DynamicPrintConfig &config)
{
    if (m_nozzle_group_result) {
        // A grouping was already seeded from the reloaded result (initialize_from_context). Publish it
        // onto m_result so extract_result() carries it. (The reference relies on the streaming-export
        // handover for this and returns early here; the reprocess path has no such handover.)
        m_result.nozzle_group_result = m_nozzle_group_result;
        return;
    }

    int filament_count = std::max(1, min_filament_count);
    filament_count = std::max(filament_count, static_cast<int>(m_filament_maps.size()));

    std::vector<int> filament_map = m_filament_maps;
    if (filament_map.empty()) {
        filament_map.assign(filament_count, 0);
    } else if (static_cast<int>(filament_map.size()) < filament_count) {
        filament_map.resize(filament_count, filament_map.front());
    }

    int min_value = *std::min_element(filament_map.begin(), filament_map.end());
    if (min_value >= 1) {
        for (int &value : filament_map) {
            value -= 1;
        }
    }

    for (int &value : filament_map) {
        value = std::max(0, value);
    }

    // On a hotend rack only the filaments the header lists are used. Without a list, and on any other printer, all are.
    std::vector<unsigned int> used_filaments;
    if (m_handle_hotend_as_extruder)
        std::copy_if(m_header_filaments.begin(), m_header_filaments.end(), std::back_inserter(used_filaments),
                     [filament_count](unsigned int filament) { return filament < static_cast<unsigned int>(filament_count); });
    if (used_filaments.empty()) {
        used_filaments.resize(filament_count);
        std::iota(used_filaments.begin(), used_filaments.end(), 0u);
    }

    // Orca: the hotends of a rack keep their filament, so the grouping needs the hotend each filament printed with. The
    // settings in the file hold it in filament_nozzle_map. Any other printer gets one nozzle per extruder.
    const auto *hotend_map = config.option<ConfigOptionInts>("filament_nozzle_map");
    const auto is_hotend = [](int hotend) { return hotend >= 0 && hotend < static_cast<int>(MAXIMUM_EXTRUDER_NUMBER); };
    const bool has_hotends = m_handle_hotend_as_extruder && hotend_map && hotend_map->size() >= static_cast<size_t>(filament_count) &&
                             std::all_of(used_filaments.begin(), used_filaments.end(),
                                         [&](unsigned int filament) { return is_hotend(hotend_map->values[filament]); });
    std::vector<int> filament_nozzle_map = filament_map;
    // An unused filament can name no hotend, and takes the first one.
    if (has_hotends)
        std::transform(hotend_map->values.begin(), hotend_map->values.begin() + filament_count, filament_nozzle_map.begin(),
                       [&](int hotend) { return is_hotend(hotend) ? hotend : 0; });

    // The list is indexed by nozzle id. A manual map holds rack positions, so some entries can have no filament. They
    // stay in the list, because the H parameter of a filament change holds the same numbers.
    const int max_nozzle_id = *std::max_element(filament_nozzle_map.begin(), filament_nozzle_map.end());

    std::string nozzle_diameter = format_diameter_to_str(DEFAULT_TOOLPATH_WIDTH);
    std::vector<MultiNozzleUtils::NozzleInfo> nozzle_list;
    nozzle_list.reserve(static_cast<size_t>(max_nozzle_id) + 1);
    for (int nozzle_id = 0; nozzle_id <= max_nozzle_id; ++nozzle_id) {
        MultiNozzleUtils::NozzleInfo info;
        info.diameter    = nozzle_diameter;
        info.volume_type = NozzleVolumeType::nvtStandard;
        info.extruder_id = has_hotends ? 0 : nozzle_id;
        info.group_id    = nozzle_id;
        nozzle_list.emplace_back(std::move(info));
    }

    if (has_hotends) {
        // The flow type picks the machine limits of a hotend.
        const auto *volume_map = config.option<ConfigOptionInts>("filament_volume_map");
        const bool has_volumes = volume_map && volume_map->size() >= static_cast<size_t>(filament_count);
        const auto describe_hotend = [&](int filament) {
            MultiNozzleUtils::NozzleInfo &hotend = nozzle_list[filament_nozzle_map[filament]];
            hotend.extruder_id = filament_map[filament];
            if (has_volumes)
                hotend.volume_type = NozzleVolumeType(volume_map->values[filament]);
        };
        for (int i = 0; i < filament_count; ++i)
            describe_hotend(i);
        // The slicer sets the toolhead and flow type of the used filaments only. An unused one can name the same hotend
        // with other values, so the used ones go last.
        for (unsigned int filament : used_filaments)
            describe_hotend(static_cast<int>(filament));
    }

    auto result = MultiNozzleUtils::LayeredNozzleGroupResult::create(filament_nozzle_map, nozzle_list, used_filaments);
    if (result) {
        result->set_handle_nozzle_as_extruder(has_hotends);
        m_nozzle_group_result        = std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(*result);
        m_result.nozzle_group_result = m_nozzle_group_result;
    }
}

bool GCodeProcessor::use_multi_nozzle_change_time_model() const
{
    // Multi-nozzle context = a printer that can incur nozzle-change events the single-arg model
    // cannot distinguish: either a multi-extruder machine (nozzle_diameter has >1 physical extruder,
    // e.g. H2D/X2D/H2D-Pro) or an extruder that carries a nozzle cluster (extruder_max_nozzle_count>1,
    // e.g. H2C's {1,6}). Every single-extruder single-nozzle printer (X1/P1/A1/H2S/A2L) fails both
    // tests → false → they keep the byte-frozen single-arg time model. Both members are populated by
    // apply_config (each overload) and cleared in reset(), so this is stream-time safe.
    if (m_nozzle_diameter.size() > 1)
        return true;
    for (int count : m_extruder_max_nozzle_count)
        if (count > 1)
            return true;
    return false;
}

// The richer hotend-change time model. It resolves the target nozzle from the nozzle-grouping result
// (by the H<nozzle> id when present, else the filament's first nozzle) and splits the change into three
// independent costs — physical-extruder switch, nozzle-in-extruder change, and filament-in-nozzle
// change — so a multi-nozzle print's ETA reflects only the transitions that actually occur.
// Estimator-gated: for the single-nozzle fleet it delegates to the single-arg model, so their time
// estimate — hence exported g-code — is unchanged.
//
// Orca:
//  - The nozzle-grouping result is stored on m_result. Both resolver methods are virtual on
//    NozzleGroupResultBase, so no down-cast is needed.
//  - The flush delay is attributed via a Tool_change move-type block with no extrusion role (mirroring
//    the single-arg convention) rather than an erFlush-stamped block, to keep the delay out of the
//    per-role feature-time distribution, so the multi-nozzle delta stays a pure ETA/time shift.
//  - Beyond total_(flush_)filament_changes, the richer counters (total_extruder_changes / load /
//    unload / tool_change time) are maintained in the matching branches so the multi-nozzle
//    GCodeViewer stats do not regress to zero. These are UI-only (not written to g-code).
std::optional<MultiNozzleUtils::NozzleInfo> GCodeProcessor::resolve_target_nozzle(
    const MultiNozzleUtils::NozzleGroupResultBase &group, int id, int nozzle_id) const
{
    std::optional<MultiNozzleUtils::NozzleInfo> info;
    if (nozzle_id != -1)
        info = group.get_nozzle_from_id(nozzle_id);
    if (!info) {
        auto used_nozzles = group.get_nozzles_for_filament(id);
        if (!used_nozzles.empty())
            info = used_nozzles.front();
    }
    return info;
}

void GCodeProcessor::process_filament_change(int id, int nozzle_id)
{
    // Gate: outside the multi-nozzle context, or when the nozzle-grouping result is not available
    // (the export of a printer without a rack sets it after the stream), run the existing single-arg model byte-for-byte.
    // The hotends of a rack keep their filament, which the single-arg model cannot tell, so a rack printer
    // takes the grouping handed over before the stream, or read from the settings of an opened file.
    const auto& nozzle_group = m_handle_hotend_as_extruder ? m_nozzle_group_result : m_result.nozzle_group_result;
    if (!use_multi_nozzle_change_time_model() || !nozzle_group) {
        // Orca: occupancy bookkeeping is deliberately decoupled from the gated change-time model:
        // the per-slot machine-limit resolution needs the recorder during the streaming pass,
        // where the richer time model stays byte-frozen behind the result-field gate above.
        // Recorder writes have no time effect.
        if (m_nozzle_group_result) {
            if (auto info = resolve_target_nozzle(*m_nozzle_group_result, id, nozzle_id))
                m_nozzle_status_recorder.set_nozzle_status(info->group_id, id, info->extruder_id);
        }
        process_filament_change(id);
        return;
    }

    assert(id < m_result.filaments_count);
    const int prev_extruder_id = get_extruder_id(false);
    const int prev_filament_id = get_filament_id(false);
    float     extra_time       = 0.0f;

    // A same-filament re-select with no explicit nozzle target costs nothing.
    if (prev_filament_id == id && nozzle_id == -1)
        return;

    // Resolve the destination nozzle: by explicit H<nozzle> id first, else the filament's first nozzle.
    std::optional<MultiNozzleUtils::NozzleInfo> target_nozzle_info = resolve_target_nozzle(*nozzle_group, id, nozzle_id);
    // Nor does one that names the rack hotend already on the toolhead.
    if (m_handle_hotend_as_extruder && prev_filament_id == id && target_nozzle_info && target_nozzle_info->extruder_id == prev_extruder_id &&
        target_nozzle_info->group_id == m_nozzle_status_recorder.get_nozzle_in_extruder(prev_extruder_id))
        return;

    if (prev_extruder_id != -1)
        m_last_filament_id[prev_extruder_id] = static_cast<unsigned char>(prev_filament_id);

    if (!target_nozzle_info)
        return;

    const int new_extruder_id          = target_nozzle_info->extruder_id;
    const int old_extruder_id          = prev_extruder_id;
    const int new_nozzle_id_in_extruder = target_nozzle_info->group_id;
    const int old_nozzle_id_in_extruder = m_nozzle_status_recorder.get_nozzle_in_extruder(new_extruder_id);
    const int new_filament_id          = id;
    const int old_filament_in_nozzle   = m_nozzle_status_recorder.get_filament_in_nozzle(new_nozzle_id_in_extruder);
    const int old_filament_in_extruder = m_nozzle_status_recorder.get_filament_in_nozzle(old_nozzle_id_in_extruder);

    // Swapping rack hotends is a tool change. The filament is unloaded and loaded only if the hotend is empty or held another one.
    const bool nozzle_change             = new_nozzle_id_in_extruder != old_nozzle_id_in_extruder;
    const bool extruder_change           = new_extruder_id != old_extruder_id || (m_handle_hotend_as_extruder && nozzle_change);
    const bool nozzle_in_extruder_change = !m_handle_hotend_as_extruder && nozzle_change;
    const bool filament_in_nozzle_change = new_filament_id != old_filament_in_nozzle;

    // Orca: attribute the accumulated volume usage to the OLD extruder before switching state. Unlike
    // an unconditional call, the single-arg model (and every other Orca estimator path) skips this on
    // the very first tool-select (prev_extruder_id == -1) where there is no prior filament segment to
    // close out. Matching that keeps H2C's initial `T<fil> H<n>` byte-identical to its single-arg
    // baseline; every subsequent change closes out identically.
    if (prev_extruder_id != -1)
        process_filaments(CustomGCode::ToolChange);

    m_result.lock();
    if (extruder_change && old_extruder_id != -1) {
        const float t = get_extruder_change_time(new_extruder_id);
        extra_time += t;
        m_result.print_statistics.total_tool_change_time += t;   // Orca-only stat
        m_result.print_statistics.total_extruder_changes += 1;   // Orca-only stat
    }
    if (nozzle_in_extruder_change || filament_in_nozzle_change) {
        if (old_filament_in_extruder >= 0) {
            const float t = get_filament_unload_time(static_cast<size_t>(old_filament_in_extruder));
            extra_time += t;
            m_result.print_statistics.total_filament_unload_time += t; // Orca-only stat
            m_result.print_statistics.unload_time_per_filament[static_cast<size_t>(old_filament_in_extruder)] += t;
        }
        m_time_processor.extruder_unloaded = false;
        const float t = get_filament_load_time(static_cast<size_t>(new_filament_id));
        extra_time += t;
        m_result.print_statistics.total_filament_load_time += t;       // Orca-only stat
        if (new_filament_id >= 0)
            m_result.print_statistics.load_time_per_filament[static_cast<size_t>(new_filament_id)] += t;
        if (filament_in_nozzle_change && old_filament_in_nozzle != -1)
            m_result.print_statistics.total_flush_filament_changes += 1;
    }
    if (prev_filament_id != -1)
        m_result.print_statistics.total_filament_changes += 1;
    m_result.unlock();

    if (new_extruder_id != -1)
        m_filament_id[new_extruder_id] = static_cast<unsigned char>(new_filament_id);
    m_extruder_id = static_cast<unsigned char>(new_extruder_id);

    // Record the resulting nozzle/extruder occupancy so the next change can classify itself.
    m_nozzle_status_recorder.set_nozzle_status(new_nozzle_id_in_extruder, new_filament_id, new_extruder_id);

    m_cp_color.current = m_extruder_colors[new_filament_id];

    // Same tool-change move + zero-distance time block plumbing as the single-arg model, so the flush
    // delay lands on a Tool_change block (kept out of the per-role feature-time distribution).
    store_move_vertex(EMoveType::Tool_change);

    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        if (!machine.enabled)
            continue;
        TimeBlock block;
        block.move_id             = static_cast<unsigned int>(m_result.moves.size()) - 1;
        block.move_type           = EMoveType::Tool_change;
        block.skippable_type      = m_skippable_type;
        block.layer_id            = std::max<unsigned int>(1, m_layer_id);
        block.g1_line_id          = m_g1_line_id;
        block.flags.prepare_stage = m_processing_start_custom_gcode;
        block.distance            = 0.0f;
        block.calculate_trapezoid();
        machine.blocks.push_back(block);
    }

    simulate_st_synchronize(extra_time, EMoveType::Tool_change);

    m_machine_config_idx = get_machine_config_idx();
}

void GCodeProcessor::process_filament_change(int id)
{
    assert(id < m_result.filaments_count);
    int prev_extruder_id = get_extruder_id(false);
    int prev_filament_id = get_filament_id(false);
    int next_extruder_id = m_filament_maps[id];
    int next_filament_id = id;
    float extra_time = 0;
    unsigned int filament_changes_delta = 0;
    unsigned int extruder_changes_delta = 0;
    float filament_load_time_delta = 0.0f;
    float filament_unload_time_delta = 0.0f;
    float tool_change_time_delta = 0.0f;

    if (prev_filament_id == next_filament_id)
        return;

    if (prev_extruder_id != -1)
        m_last_filament_id[prev_extruder_id] = prev_filament_id;

    if (prev_extruder_id == next_extruder_id) {
        // don't need extruder change
        assert(prev_extruder_id != -1);
        process_filaments(CustomGCode::ToolChange);
        m_filament_id[next_extruder_id] = next_filament_id;
        filament_changes_delta += 1;
        const float filament_unload_time = get_filament_unload_time(static_cast<size_t>(prev_filament_id));
        extra_time += filament_unload_time;
        filament_unload_time_delta += filament_unload_time;
        m_time_processor.extruder_unloaded = false;
        const float filament_load_time = get_filament_load_time(static_cast<size_t>(next_filament_id));
        extra_time += filament_load_time;
        filament_load_time_delta += filament_load_time;
    }
    else {
        if (prev_extruder_id == -1) {
            // initialize
            m_used_filaments.on_toolchange();
            m_extruder_id = next_extruder_id;
            m_filament_id[next_extruder_id] = next_filament_id;
            m_time_processor.extruder_unloaded = false;
            const float filament_load_time = get_filament_load_time(static_cast<size_t>(next_filament_id));
            extra_time += filament_load_time;
            filament_load_time_delta += filament_load_time;
        }
        else {
            //first process cache generated by last extruder
            process_filaments(CustomGCode::ToolChange);
            //switch to current extruder
            m_extruder_id = next_extruder_id;
            if (m_last_filament_id[next_extruder_id] == (unsigned char)(-1)) {
                //no filament in current extruder
                m_filament_id[next_extruder_id] = next_filament_id;
                m_time_processor.extruder_unloaded = false;
                const float filament_load_time = get_filament_load_time(static_cast<size_t>(next_filament_id));
                extra_time += filament_load_time;
                filament_load_time_delta += filament_load_time;
            }
            else if (m_last_filament_id[next_extruder_id] != next_filament_id) {
                //need to change filament
                m_filament_id[next_extruder_id] = next_filament_id;
                filament_changes_delta += 1;
                const float filament_unload_time = get_filament_unload_time(static_cast<size_t>(prev_filament_id));
                extra_time += filament_unload_time;
                filament_unload_time_delta += filament_unload_time;
                m_time_processor.extruder_unloaded = false;
                const float filament_load_time = get_filament_load_time(static_cast<size_t>(next_filament_id));
                extra_time += filament_load_time;
                filament_load_time_delta += filament_load_time;
            }
            extruder_changes_delta += 1;
            const float tool_change_time = get_extruder_change_time(next_extruder_id);
            extra_time += tool_change_time;
            tool_change_time_delta += tool_change_time;
        }
    }

    if (filament_changes_delta > 0 || extruder_changes_delta > 0 || filament_load_time_delta > 0.0f || filament_unload_time_delta > 0.0f || tool_change_time_delta > 0.0f) {
        m_result.lock();
        m_result.print_statistics.total_filament_changes += filament_changes_delta;
        m_result.print_statistics.total_extruder_changes += extruder_changes_delta;
        m_result.print_statistics.total_filament_load_time += filament_load_time_delta;
        m_result.print_statistics.total_filament_unload_time += filament_unload_time_delta;
        // Every load here is of next_filament_id and every unload of prev_filament_id.
        if (filament_load_time_delta > 0.0f && next_filament_id >= 0)
            m_result.print_statistics.load_time_per_filament[static_cast<size_t>(next_filament_id)] += filament_load_time_delta;
        if (filament_unload_time_delta > 0.0f && prev_filament_id >= 0)
            m_result.print_statistics.unload_time_per_filament[static_cast<size_t>(prev_filament_id)] += filament_unload_time_delta;
        m_result.print_statistics.total_tool_change_time += tool_change_time_delta;
        m_result.unlock();
    }

    m_cp_color.current = m_extruder_colors[next_filament_id];

    // Store the tool-change move first, then attribute the filament-change delay to
    // it rather than to whichever motion block happens to be pending. This keeps the
    // delay out of the per-role feature-time distribution (tool-change moves are not
    // counted as an extrusion role) while still including it in the total and
    // per-layer times.
    store_move_vertex(EMoveType::Tool_change);

    // Construct a zero-distance time block for the tool-change move on each enabled
    // machine so the synchronize below can land the delay on it. The synchronize
    // flushes with keep_last_n_blocks == 0; if fewer than two blocks are queued it
    // buffers the delay instead, and this block stays queued to receive it on a
    // later pass.
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        if (!machine.enabled)
            continue;
        TimeBlock block;
        block.move_id             = static_cast<unsigned int>(m_result.moves.size()) - 1;
        block.move_type           = EMoveType::Tool_change;
        // stamp the current SKIPPABLE type onto the tool-change block (the fleet-wide time_lapse_gcode
        // regions stamp stTimelapse); byte-inert because nothing reads the stamp until the injector
        // consumes it.
        block.skippable_type      = m_skippable_type;
        block.layer_id            = std::max<unsigned int>(1, m_layer_id);
        block.g1_line_id          = m_g1_line_id;
        block.flags.prepare_stage = m_processing_start_custom_gcode;
        block.distance            = 0.0f;
        block.calculate_trapezoid();
        machine.blocks.push_back(block);
    }

    simulate_st_synchronize(extra_time, EMoveType::Tool_change);

    m_machine_config_idx = get_machine_config_idx();
}

void GCodeProcessor::store_move_vertex(EMoveType type, EMovePathType path_type, bool internal_only)
{
    int filament_id = get_filament_id();
    const auto normal_mode = PrintEstimatedStatistics::ETimeMode::Normal;
    const size_t normal_mode_id = static_cast<size_t>(normal_mode);
    const float delta_x = std::abs(m_end_position[X] - m_start_position[X]);
    const float delta_y = std::abs(m_end_position[Y] - m_start_position[Y]);
    const float delta_z = std::abs(m_end_position[Z] - m_start_position[Z]);
    const float delta_e = std::abs(m_end_position[E] - m_start_position[E]);
    const bool has_x = delta_x > 0.0f;
    const bool has_y = delta_y > 0.0f;
    const bool has_z = delta_z > 0.0f;
    const bool has_e = delta_e > 0.0f;
    const float move_acceleration =
        (type == EMoveType::Travel) ? get_travel_acceleration(normal_mode) :
        ((type == EMoveType::Retract || type == EMoveType::Unretract) ? get_retract_acceleration(normal_mode) :
                                                                    get_acceleration(normal_mode));
    const float junction_deviation = get_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, normal_mode_id);
    const bool use_jd_jerk = (m_flavor == gcfMarlinFirmware && junction_deviation > 0.0f);
    const auto axis_jerk_for_preview = [this, use_jd_jerk, move_acceleration](Axis axis) {
        return use_jd_jerk ? get_axis_max_jerk_with_jd(normal_mode, axis, move_acceleration) : get_axis_max_jerk(normal_mode, axis);
    };
    const float jerk_x = axis_jerk_for_preview(X);
    const float jerk_y = axis_jerk_for_preview(Y);
    const float jerk_z = axis_jerk_for_preview(Z);
    const float jerk_e = axis_jerk_for_preview(E);
    const float move_jerk =
        (has_e && !has_x && !has_y && !has_z) ? jerk_e :
        (has_z && !has_x && !has_y) ? jerk_z :
        (has_x && has_y) ? std::min(jerk_x, jerk_y) :
        has_x ? jerk_x :
        has_y ? jerk_y :
        has_z ? jerk_z :
                std::min(jerk_x, jerk_y);
    m_last_line_id = (type == EMoveType::Color_change || type == EMoveType::Pause_Print || type == EMoveType::Custom_GCode) ?
        m_line_id + 1 :
        ((type == EMoveType::Seam) ? m_last_line_id : m_line_id);

    if (type == EMoveType::Travel) {
        m_result.print_statistics.total_travel_moves++;
        m_result.print_statistics.total_travel_distance += m_travel_dist;
    }

    // During the start G-code "prepare" stage the toolhead Z is not yet a real
    // print height on a normal printer, so it is pinned to the first-layer height
    // to keep the preview tidy. Belt printers are the exception: there the Z is
    // written explicitly by the belt kinematics and the designed-view back-transform
    // couples machine Z into the rendered model Y (the belt tilt mixes the height
    // and belt-feed axes). Overriding Z therefore back-transforms the last
    // prepare-stage move (the unretract before the first extrusion) to model
    // Y ~= 0, and the libvgcode path builder then draws a phantom extrusion
    // segment from Y ~= 0 to the first real toolpath. Keep the real Z for belt
    // printers so prepare-stage moves map correctly. Gated on belt_tilt_angle (set
    // from the G-code header before the body is processed) so non-belt processing
    // is byte-identical.
    const float store_z = (m_processing_start_custom_gcode && m_result.belt_tilt_angle == 0.f)
        ? m_first_layer_height
        : m_end_position[Z] - m_z_offset;

    m_result.moves.push_back({
        m_last_line_id,
        type,
        m_extrusion_role,
        static_cast<unsigned char>(filament_id),
        m_cp_color.current,
        //BBS: add plate's offset to the rendering vertices
        Vec3f(m_end_position[X] + m_x_offset, m_end_position[Y] + m_y_offset, store_z) + m_extruder_offsets[filament_id],
        static_cast<float>(m_end_position[E] - m_start_position[E]),
        m_feedrate,
        0.0f, // actual feedrate
        m_width,
        m_height,
        m_mm3_per_mm,
        m_travel_dist,
        m_fan_speed,
        m_extruder_temps[filament_id],
// ORCA: Add Pressure Advance visualization support
        m_pressure_advance,
        // ORCA: Add Acceleration visualization support
        move_acceleration,
        // ORCA: Add Jerk visualization support
        move_jerk,
        { 0.0f, 0.0f }, // time
        static_cast<float>(m_layer_id), //layer_duration: set later
        std::max<unsigned int>(1, m_layer_id) - 1,
        internal_only,
        m_object_label_id,
        m_print_z,
        // Orca: Snapshot the active percentage on every move so libvgcode can split color spans.
        measures_overhang(m_extrusion_role) ? m_overhang_percentage : NO_OVERHANG_PERCENTAGE
    });

    if (type == EMoveType::Seam) {
        m_seams_count++;
    }

    // stores stop time placeholders for later use
    if (type == EMoveType::Color_change || type == EMoveType::Pause_Print) {
        for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
            TimeMachine& machine = m_time_processor.machines[i];
            if (!machine.enabled)
                continue;

            machine.stop_times.push_back({ m_g1_line_id, 0.0f });
        }
    }
}

void GCodeProcessorResult::ObjectMass::add(const Sum &sum, const BoundingBoxf3 &extent, const BoundingBoxf3 &belt_extent, size_t layer)
{
    box.merge(extent);
    belt_box.merge(belt_extent);
    if (printed_up_to_layer.size() <= layer)
        printed_up_to_layer.resize(layer + 1);
    printed_up_to_layer[layer].add(sum);
}

void GCodeProcessorResult::ObjectMass::transform(const Transform3d &trafo)
{
    const Matrix3d linear      = trafo.linear();
    const Vec3d    translation = trafo.translation();
    for (Sum &sum : printed_up_to_layer) {
        const Vec3d moment = linear * sum.moment;
        sum.set_second_moments(linear * sum.second_moments() * linear.transpose() + moment * translation.transpose() +
                               translation * moment.transpose() + sum.mass * translation * translation.transpose());
        sum.moment = moment + sum.mass * translation;
    }
    box = belt_box;
    if (box.defined)
        box.translate(translation);
}

void GCodeProcessor::store_mass(int filament_id, float volume)
{
    if (m_skip_masses)
        return;
    // Skirt, prime tower and custom G-code belong to no object.
    const ExtrusionRole role = m_extrusion_role;
    if (volume <= 0.f || role == erNone || role == erSkirt || role == erWipeTower || role == erCustom || role == erMixed)
        return;

    const bool   has_density = size_t(filament_id) < m_result.filament_densities.size() && m_result.filament_densities[filament_id] > 0.f;
    ExtrusionMass extrusion;
    extrusion.mass   = double(volume) * (has_density ? m_result.filament_densities[filament_id] : DEFAULT_FILAMENT_DENSITY);
    // In the frame of the stored moves, the bead's center half its height below the nozzle, from the move's start to its end.
    const Vec3d half_height = 0.5 * double(m_height) * Vec3d::UnitZ();
    const Vec3d offset      = Vec3d(m_x_offset, m_y_offset, -m_z_offset) - half_height + m_extruder_offsets[filament_id].cast<double>();
    extrusion.start  = Vec3d(m_start_position[X], m_start_position[Y], m_start_position[Z]) + offset;
    extrusion.end    = Vec3d(m_end_position[X], m_end_position[Y], m_end_position[Z]) + offset;
    extrusion.volume = volume;
    extrusion.height = m_height;
    extrusion.role   = role;
    extrusion.layer  = std::max<unsigned int>(1, m_layer_id) - 1;
    if (m_pending_masses != nullptr)
        m_pending_masses->emplace_back(extrusion);
    else
        add_mass(extrusion);
}

void GCodeProcessor::add_mass(const ExtrusionMass& extrusion)
{
    const ExtrusionRole role        = extrusion.role;
    const Vec3d&        start       = extrusion.start;
    const Vec3d&        end         = extrusion.end;
    const double        mass        = extrusion.mass;
    const Vec3d         half_height = 0.5 * double(extrusion.height) * Vec3d::UnitZ();
    // The second moments of a uniform segment, m (2 s s^T + s e^T + e s^T + 2 e e^T) / 6: its diagonal, and the entries for
    // the axis pairs xy, xz and yz.
    const auto lhs = [](const Vec3d &v) { return Vec3d(v.x(), v.x(), v.y()); };
    const auto rhs = [](const Vec3d &v) { return Vec3d(v.y(), v.z(), v.z()); };
    const GCodeProcessorResult::ObjectMass::Sum sum{
        mass, double(extrusion.volume), 0.5 * mass * (start + end),
        mass / 3. * (start.cwiseProduct(start) + start.cwiseProduct(end) + end.cwiseProduct(end)),
        mass / 6. * (2. * lhs(start).cwiseProduct(rhs(start)) + lhs(start).cwiseProduct(rhs(end)) + lhs(end).cwiseProduct(rhs(start)) +
                     2. * lhs(end).cwiseProduct(rhs(end))) };
    // Of the bead's center line and its height, as its width is only estimated. Merged, as a wall along an axis is flat.
    BoundingBoxf3 extent;
    extent.merge(start.cwiseMin(end) - half_height);
    extent.merge(start.cwiseMax(end) + half_height);
    BoundingBoxf3 belt_extent;
    if (m_belt_linear) {
        const Vec3d belt_start       = *m_belt_linear * start;
        const Vec3d belt_end         = *m_belt_linear * end;
        const Vec3d belt_half_height = (*m_belt_linear * half_height).cwiseAbs();
        belt_extent.merge(belt_start.cwiseMin(belt_end) - belt_half_height);
        belt_extent.merge(belt_start.cwiseMax(belt_end) + belt_half_height);
    }
    const bool   part  = role != erBrim && !is_support(role);
    const size_t layer = extrusion.layer;

    m_result.plate_mass.add(sum, extent, belt_extent, layer);
    // The brim belongs to the plate alone.
    if (role == erBrim || !m_mass_locator)
        return;
    const auto add = [&sum, &extent, &belt_extent, layer](std::vector<GCodeProcessorResult::ObjectMass> &masses, int index) {
        if (index < 0)
            return;
        if (masses.size() <= size_t(index))
            masses.resize(index + 1);
        masses[index].add(sum, extent, belt_extent, layer);
    };
    // At the nozzle's height, which the layers print at.
    const MassLocation location = m_mass_locator(0.5 * (start + end) + half_height, !part);
    if (part) {
        add(m_result.object_masses, location.object);
        add(m_result.body_masses, location.body);
    } else
        add(m_result.support_masses, location.object);
}

void GCodeProcessor::finalize_object_masses()
{
    const auto accumulate = [](GCodeProcessorResult::ObjectMass &object) {
        for (size_t i = 1; i < object.printed_up_to_layer.size(); ++i)
            object.printed_up_to_layer[i].add(object.printed_up_to_layer[i - 1]);
    };
    accumulate(m_result.plate_mass);
    for (GCodeProcessorResult::ObjectMass &object : m_result.object_masses)
        accumulate(object);
    for (GCodeProcessorResult::ObjectMass &body : m_result.body_masses)
        accumulate(body);
    for (GCodeProcessorResult::ObjectMass &support : m_result.support_masses)
        accumulate(support);
}

void GCodeProcessor::set_extrusion_role(ExtrusionRole role)
{
    m_used_filaments.process_role_cache(this);
    m_extrusion_role = role;
}

// Resolve a SKIPPABLE_TYPE payload to a SkipType. Only meaningful inside a SKIPPABLE region.
void GCodeProcessor::set_skippable_type(const std::string_view type)
{
    if (!m_skippable) {
        m_skippable_type = SkipType::stNone;
        return;
    }
    auto iter = skip_type_map.find(type);
    if (iter != skip_type_map.end()) {
        m_skippable_type = iter->second;
    } else {
        m_skippable_type = SkipType::stOther;
    }
}

float GCodeProcessor::minimum_feedrate(PrintEstimatedStatistics::ETimeMode mode, float feedrate) const
{
    if (m_time_processor.machine_limits.machine_min_extruding_rate.empty())
        return feedrate;

    return std::max(feedrate, get_option_value(m_time_processor.machine_limits.machine_min_extruding_rate, static_cast<size_t>(mode)));
}

float GCodeProcessor::minimum_travel_feedrate(PrintEstimatedStatistics::ETimeMode mode, float feedrate) const
{
    if (m_time_processor.machine_limits.machine_min_travel_rate.empty())
        return feedrate;

    return std::max(feedrate, get_option_value(m_time_processor.machine_limits.machine_min_travel_rate, static_cast<size_t>(mode)));
}

// Machine slot of the nozzle currently mounted in the active extruder. Slot 0 (the historical
// single-slot read) whenever there is no grouping context (bare g-code import), no active
// extruder yet, or the nozzle/extruder is unknown to the recorder.
int GCodeProcessor::get_machine_config_idx() const
{
    const int extruder_id = get_extruder_id(false);
    if (!m_nozzle_group_result || extruder_id < 0)
        return 0;
    const int nozzle_id = m_nozzle_status_recorder.get_nozzle_in_extruder(extruder_id);
    auto nozzle_info = m_nozzle_group_result->get_nozzle_from_id(nozzle_id);
    // Orca: bounds guard — a stale grouping context after a printer swap must not index OOB.
    if (!nozzle_info || extruder_id >= (int) m_result.extruder_types.size())
        return 0;
    return std::max(0, get_config_index_base(nozzle_info->volume_type, m_result.extruder_types[extruder_id],
                                             extruder_id + 1, m_result.printer_extruder_variant,
                                             m_result.printer_extruder_id));
}

// Speed/acceleration limit arrays are slot-major with two mode entries per machine slot:
// [slot*2 + mode]. Single-variant printers have one slot, so the 2-arg forms (slot 0) read
// exactly the historical [mode] entry.
float GCodeProcessor::get_axis_max_feedrate(PrintEstimatedStatistics::ETimeMode mode, Axis axis) const
{
    return get_axis_max_feedrate(mode, axis, 0);
}

float GCodeProcessor::get_axis_max_feedrate(PrintEstimatedStatistics::ETimeMode mode, Axis axis, int machine_idx) const
{
    const size_t pos = static_cast<size_t>(machine_idx) * 2 + static_cast<size_t>(mode);
    switch (axis)
    {
    case X: { return get_option_value(m_time_processor.machine_limits.machine_max_speed_x, pos); }
    case Y: { return get_option_value(m_time_processor.machine_limits.machine_max_speed_y, pos); }
    case Z: { return get_option_value(m_time_processor.machine_limits.machine_max_speed_z, pos); }
    case E: { return get_option_value(m_time_processor.machine_limits.machine_max_speed_e, pos); }
    default: { return 0.0f; }
    }
}

float GCodeProcessor::get_axis_max_acceleration(PrintEstimatedStatistics::ETimeMode mode, Axis axis) const
{
    return get_axis_max_acceleration(mode, axis, 0);
}

float GCodeProcessor::get_axis_max_acceleration(PrintEstimatedStatistics::ETimeMode mode, Axis axis, int machine_idx) const
{
    const size_t pos = static_cast<size_t>(machine_idx) * 2 + static_cast<size_t>(mode);
    switch (axis)
    {
    case X: { return get_option_value(m_time_processor.machine_limits.machine_max_acceleration_x, pos); }
    case Y: { return get_option_value(m_time_processor.machine_limits.machine_max_acceleration_y, pos); }
    case Z: { return get_option_value(m_time_processor.machine_limits.machine_max_acceleration_z, pos); }
    case E: { return get_option_value(m_time_processor.machine_limits.machine_max_acceleration_e, pos); }
    default: { return 0.0f; }
    }
}

float GCodeProcessor::get_axis_max_jerk_with_jd(PrintEstimatedStatistics::ETimeMode mode, Axis axis, float acceleration) const
{
    if (axis != X && axis != Y && axis != Z && axis != E)
        return 0.0f;

    const size_t id = static_cast<size_t>(mode);
    const float jd = get_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, id);
    if (jd <= 0.0f)
        return 0.0f;

    const float axis_max_acc = get_axis_max_acceleration(mode, axis);
    float effective_acc = acceleration;
    if (effective_acc <= 0.0f)
        effective_acc = get_acceleration(mode);
    if (axis_max_acc > 0.0f)
        effective_acc = effective_acc > 0.0f ? std::min(effective_acc, axis_max_acc) : axis_max_acc;
    if (effective_acc <= 0.0f)
        return 0.0f;

    return std::sqrt(jd * effective_acc * 2.5f);
}

float GCodeProcessor::get_axis_max_jerk_with_jd(PrintEstimatedStatistics::ETimeMode mode, Axis axis) const
{
    return get_axis_max_jerk_with_jd(mode, axis, get_acceleration(mode));
}

float GCodeProcessor::get_junction_deviation(PrintEstimatedStatistics::ETimeMode mode, float acceleration) const
{
    const size_t id = static_cast<size_t>(mode);

    // Klipper derives junction deviation from the live toolhead acceleration,
    // before a move is constrained by Z or extruder limits.
    if (m_flavor == gcfKlipper) {
        // machine_max_jerk_x holds the square corner velocity; process_SET_VELOCITY_LIMIT() writes it.
        const float scv = get_option_value(m_time_processor.machine_limits.machine_max_jerk_x, id);
        acceleration = m_time_processor.machines[id].acceleration;
        if (scv <= 0.0f || acceleration <= 0.0f)
            return 0.0f;
        return sqr(scv) * (std::sqrt(2.0f) - 1.0f) / acceleration;
    }

    // Marlin 2 plans with junction deviation only when M205 J > 0; classic jerk leaves it at 0.
    if (m_flavor == gcfMarlinFirmware)
        return get_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, id);

    return 0.0f;
}

float GCodeProcessor::calc_junction_acceleration(const TimeBlock& block, const Vec4f& junction_unit_vec,
                                                 PrintEstimatedStatistics::ETimeMode mode) const
{
    float junction_acceleration = block.acceleration;
    for (unsigned char a = X; a <= E; ++a) {
        if (junction_unit_vec[a] == 0.0f)
            continue;
        const float axis_max_acceleration = get_axis_max_acceleration(mode, static_cast<Axis>(a), m_machine_config_idx);
        if (axis_max_acceleration > 0.0f)
            junction_acceleration = std::min(junction_acceleration, std::abs(axis_max_acceleration / junction_unit_vec[a]));
    }
    return junction_acceleration;
}

// Ported from PrusaSlicer (src/libslic3r/GCode/GCodeProcessor.cpp).
float GCodeProcessor::calc_vmax_junction_deviation(const TimeBlock& block, const TimeMachine::State& prev,
                                                   const TimeMachine::State& curr, bool has_prev_move,
                                                   PrintEstimatedStatistics::ETimeMode mode) const
{
    if (m_flavor == gcfKlipper) {
        if (!has_prev_move || curr.enter_direction.isZero() || prev.exit_direction.isZero())
            return 0.0f;
        const TimeBlock& previous = m_time_processor.machines[static_cast<size_t>(mode)].blocks.back();
        double limit = std::min(sqr(double(block.feedrate_profile.cruise)), sqr(double(prev.feedrate)));
        const double extrude_ratio_change = std::abs(curr.axis_feedrate[E] / curr.feedrate -
                                                   prev.axis_feedrate[E] / prev.feedrate);
        // Klipper's instantaneous_corner_velocity defaults to 1 mm/s.
        // It is independent of machine_max_jerk_e; custom firmware values
        // cannot be inferred from the slicer's jerk setting.
        if (extrude_ratio_change > 0.0f)
            limit = std::min(limit, sqr(1.0 / extrude_ratio_change));
        // Recover directions from the double-precision axis velocities: float
        // unit vectors lose the angle between nearly collinear short segments.
        const Vec3d prev_direction = Vec3d(prev.axis_feedrate[X], prev.axis_feedrate[Y], prev.axis_feedrate[Z]).normalized();
        const Vec3d curr_direction = Vec3d(curr.axis_feedrate[X], curr.axis_feedrate[Y], curr.axis_feedrate[Z]).normalized();
        const double cosine = std::clamp(-prev_direction.dot(curr_direction), -1.0, 1.0);
        const double sin_half = std::sqrt(0.5 * (1.0 - cosine));
        const double cos_half = std::sqrt(0.5 * (1.0 + cosine));
        if (sin_half < 1.0 && cos_half > 0.0) {
            const double radius = sin_half / (1.0 - sin_half);
            const double half_tan = 0.5 * sin_half / cos_half;
            // Not the std::min of a list, a library call with MSVC.
            limit = std::min(limit, radius * block.junction_deviation * block.acceleration);
            limit = std::min(limit, radius * previous.junction_deviation * previous.acceleration);
            limit = std::min(limit, half_tan * block.distance * block.acceleration);
            limit = std::min(limit, half_tan * previous.distance * previous.acceleration);
        }
        return std::sqrt(limit);
    }
    const float junction_deviation = get_junction_deviation(mode, block.acceleration);
    if (junction_deviation <= 0.0f)
        return -1.0f; // classic jerk machine, the caller keeps its own computation
    if (!has_prev_move)
        return 0.0f;  // starts from rest, the planner raises this on the reverse pass

    // Unit vectors over XYZE keep this a cosine. Scaling by 1 / XYZ distance
    // leaves an E term that makes extruding corners appear straighter.
    // Marlin normalizes over XYZE; the Klipper branch above uses XYZ only.
    float junction_cos_theta = (-prev.jd_unit_vec).dot(curr.jd_unit_vec);
    if (junction_cos_theta > 0.999999f)
        return 0.0f; // the path doubles back, the machine has to stop
    junction_cos_theta = std::max(junction_cos_theta, -0.999999f); // guards the division below

    const float sin_theta_d2 = std::sqrt(0.5f * (1.0f - junction_cos_theta)); // always positive
    const Vec4f junction_vec = curr.jd_unit_vec - prev.jd_unit_vec;
    const float junction_vec_norm = junction_vec.norm();
    const Vec4f junction_unit_vec = (junction_vec_norm > 0.0f) ? Vec4f(junction_vec / junction_vec_norm)
                                                               : Vec4f(0.0f, 0.0f, 0.0f, 0.0f);
    const float junction_acceleration = calc_junction_acceleration(block, junction_unit_vec, mode);

    float vmax_junction_sqr = (junction_acceleration * junction_deviation * sin_theta_d2) / (1.0f - sin_theta_d2);

    // Marlin's JD_HANDLE_SMALL_SEGMENTS: a short move through a shallow corner is treated as an arc and
    // capped by the centripetal acceleration it needs.
    if (block.distance < 1.0f && junction_cos_theta < -0.7071067812f) {
        // Fast acos(-t), max. error +-0.033rad. MinMax polynomial by W. Randolph Franklin:
        // https://wrf.ecse.rpi.edu/Research/Short_Notes/arcsin/onlyelem.html
        const float neg = junction_cos_theta < 0.0f ? -1.0f : 1.0f;
        const float t = neg * junction_cos_theta;
        const float asinx = 0.032843707f + t * (-1.451838349f + t * (29.66153956f + t * (-131.1123477f +
                            t * (262.8130562f + t * (-242.7199627f + t * (84.31466202f))))));
        const float junction_theta = float(0.5 * M_PI) + neg * asinx; // acos(-t), bottoms out at 0.033
        vmax_junction_sqr = std::min(vmax_junction_sqr, (block.distance * junction_acceleration) / junction_theta);
    }

    // Never faster than either of the two moves the junction joins.
    vmax_junction_sqr = std::min(vmax_junction_sqr, std::min(sqr(block.feedrate_profile.cruise), sqr(prev.feedrate)));
    return std::sqrt(vmax_junction_sqr);
}

float GCodeProcessor::get_axis_max_jerk(PrintEstimatedStatistics::ETimeMode mode, Axis axis) const
{
    const size_t id = static_cast<size_t>(mode);
    const float jd = get_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, id);
    if (m_flavor == gcfMarlinFirmware && jd > 0.0f) {
        return get_axis_max_jerk_with_jd(mode, axis);
    }

    switch (axis)
    {
    case X: { return get_option_value(m_time_processor.machine_limits.machine_max_jerk_x, id); }
    case Y: { return get_option_value(m_time_processor.machine_limits.machine_max_jerk_y, id); }
    case Z: { return get_option_value(m_time_processor.machine_limits.machine_max_jerk_z, id); }
    case E: { return get_option_value(m_time_processor.machine_limits.machine_max_jerk_e, id); }
    default: { return 0.0f; }
    }
}

Vec3f GCodeProcessor::get_xyz_max_jerk(PrintEstimatedStatistics::ETimeMode mode) const
{
    // Default values from config
    const size_t id = static_cast<size_t>(mode);
    float jx = 0.0f;
    float jy = 0.0f;
    float jz = 0.0f;
    const float jd = get_option_value(m_time_processor.machine_limits.machine_max_junction_deviation, id);

    // Classic Jerk: Junction Deviation is only supported by Marlin firmware when using a JD value greater than 0.
    if (m_flavor != gcfMarlinFirmware || jd <= 0.0f)
    {
        jx = get_option_value(m_time_processor.machine_limits.machine_max_jerk_x, id);
        jy = get_option_value(m_time_processor.machine_limits.machine_max_jerk_y, id);
        jz = get_option_value(m_time_processor.machine_limits.machine_max_jerk_z, id);
    }
    else
    {
        jx = get_axis_max_jerk_with_jd(mode, X);
        jy = get_axis_max_jerk_with_jd(mode, Y);
        jz = get_axis_max_jerk_with_jd(mode, Z);
    }

    return Vec3f(jx, jy, jz);
}

float GCodeProcessor::get_retract_acceleration(PrintEstimatedStatistics::ETimeMode mode) const
{
    size_t id = static_cast<size_t>(mode);
    return (id < m_time_processor.machines.size()) ? m_time_processor.machines[id].retract_acceleration : DEFAULT_RETRACT_ACCELERATION;
}

void GCodeProcessor::set_retract_acceleration(PrintEstimatedStatistics::ETimeMode mode, float value)
{
    size_t id = static_cast<size_t>(mode);
    if (id < m_time_processor.machines.size()) {
        m_time_processor.machines[id].retract_acceleration = (m_time_processor.machines[id].max_retract_acceleration == 0.0f) ? value :
            // Clamp the acceleration with the maximum.
            std::min(value, m_time_processor.machines[id].max_retract_acceleration);
    }
}

float GCodeProcessor::get_acceleration(PrintEstimatedStatistics::ETimeMode mode) const
{
    size_t id = static_cast<size_t>(mode);
    return (id < m_time_processor.machines.size()) ? m_time_processor.machines[id].acceleration : DEFAULT_ACCELERATION;
}

void GCodeProcessor::set_acceleration(PrintEstimatedStatistics::ETimeMode mode, float value)
{
    size_t id = static_cast<size_t>(mode);
    if (id < m_time_processor.machines.size()) {
        m_time_processor.machines[id].acceleration = (m_time_processor.machines[id].max_acceleration == 0.0f) ? value :
            // Clamp the acceleration with the maximum.
            std::min(value, m_time_processor.machines[id].max_acceleration);
    }
}

float GCodeProcessor::get_travel_acceleration(PrintEstimatedStatistics::ETimeMode mode) const
{
    size_t id = static_cast<size_t>(mode);
    return (id < m_time_processor.machines.size()) ? m_time_processor.machines[id].travel_acceleration : DEFAULT_TRAVEL_ACCELERATION;
}

void GCodeProcessor::set_travel_acceleration(PrintEstimatedStatistics::ETimeMode mode, float value)
{
    size_t id = static_cast<size_t>(mode);
    if (id < m_time_processor.machines.size()) {
        m_time_processor.machines[id].travel_acceleration = (m_time_processor.machines[id].max_travel_acceleration == 0.0f) ? value :
            // Clamp the acceleration with the maximum.
            std::min(value, m_time_processor.machines[id].max_travel_acceleration);
    }
}

float GCodeProcessor::get_filament_load_time(size_t extruder_id)
{
    //BBS: change load time to machine config and all extruder has same value
    return m_time_processor.extruder_unloaded ? 0.0f : m_time_processor.filament_load_times;
}

float GCodeProcessor::get_filament_unload_time(size_t extruder_id)
{
    //BBS: change unload time to machine config and all extruder has same value
    return m_time_processor.extruder_unloaded ? 0.0f : m_time_processor.filament_unload_times;
}

float GCodeProcessor::get_extruder_change_time(size_t extruder_id)
{
    //TODO: all extruder has the same value ?
    return m_time_processor.machine_tool_change_time;
}

//BBS
int GCodeProcessor::get_filament_vitrification_temperature(size_t extrude_id)
{
    if (extrude_id < m_result.filament_vitrification_temperature.size())
        return m_result.filament_vitrification_temperature[extrude_id];
    else
        return 0;
}

void GCodeProcessor::process_custom_gcode_time(CustomGCode::Type code)
{
    //FIXME this simulates st_synchronize! is it correct?
    // The estimated time may be longer than the real print time.
    simulate_st_synchronize();
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        if (!machine.enabled)
            continue;

        TimeMachine::CustomGCodeTime& gcode_time = machine.gcode_time;
        gcode_time.needed = true;
        if (gcode_time.cache != 0.0f) {
            gcode_time.times.push_back({ code, gcode_time.cache });
            gcode_time.cache = 0.0f;
        }
    }
}

void GCodeProcessor::process_filaments(CustomGCode::Type code)
{
    if (code == CustomGCode::ColorChange)
        m_used_filaments.process_color_change_cache();

    if (code == CustomGCode::ToolChange) {
        m_used_filaments.process_model_cache(this);
        m_used_filaments.process_wipe_tower_cache(this);
        m_used_filaments.process_support_cache(this);
        m_used_filaments.process_total_volume_cache(this);
        m_used_filaments.on_toolchange();
        //BBS: reset remaining filament
        size_t last_extruder_id = get_extruder_id();
        m_remaining_volume[last_extruder_id] = m_nozzle_volume[last_extruder_id];
    }
}

void GCodeProcessor::calculate_time(GCodeProcessorResult& result, size_t keep_last_n_blocks, float additional_time, EMoveType target_move_type, bool is_final)
{
    // calculate times
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        TimeMachine& machine = m_time_processor.machines[i];
        machine.klipper = m_flavor == gcfKlipper;
        machine.calculate_time(m_result, static_cast<PrintEstimatedStatistics::ETimeMode>(i), keep_last_n_blocks, additional_time, target_move_type, is_final);
    }
    // Only filled for the normal mode, and cleared below to reuse its memory.
    std::vector<TimeMachine::ActualSpeedMove>& actual_speed_moves =
        m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].actual_speed_moves;

    // actual_speed_moves holds, per block in move order, the moves to insert before the block's move and then an
    // entry without a position for that move; positioned entries after the last such entry are dropped.
    GCodeProcessorResult::Moves& moves = result.moves;
    size_t inserted_actual_speed_moves_count = 0;
    size_t kept                              = 0;
    size_t group_start                       = 0;
    for (size_t i = 0; i < actual_speed_moves.size(); ++i) {
        if (actual_speed_moves[i].position.has_value())
            continue;
        const unsigned int move_id = actual_speed_moves[i].move_id;
        // A VG1 block has no move of its own, so its id can fall behind the previous block's or point past the list.
        if (move_id < moves.size() && (kept == 0 || move_id > actual_speed_moves[kept - 1].move_id)) {
            inserted_actual_speed_moves_count += i - group_start;
            moves[move_id].actual_feedrate = actual_speed_moves[i].actual_feedrate;
            // A seam vertex right after a block's move shares its actual speed.
            if (move_id + 1 < moves.size() && moves[move_id + 1].type == EMoveType::Seam)
                moves[move_id + 1].actual_feedrate = actual_speed_moves[i].actual_feedrate;
            for (size_t j = group_start; j <= i; ++j, ++kept)
                if (kept != j)
                    actual_speed_moves[kept] = std::move(actual_speed_moves[j]);
        }
        group_start = i + 1;
    }
    actual_speed_moves.erase(actual_speed_moves.begin() + kept, actual_speed_moves.end());

    // Walks the blocks back to front, so each shifted move is moved once, into its final slot. Those past the end of the
    // list are added at the end, which saves constructing empty moves there first.
    const size_t old_size = moves.size();
    size_t read  = old_size; // one past the last move not yet placed
    size_t write = old_size + inserted_actual_speed_moves_count; // one past the last free slot
    if (m_moves_past_end.size() < inserted_actual_speed_moves_count)
        m_moves_past_end.resize(inserted_actual_speed_moves_count);
    const auto place = [this, &moves, &write, old_size](const GCodeProcessorResult::MoveVertex& move) {
        --write;
        (write < old_size ? moves[write] : m_moves_past_end[write - old_size]) = move;
    };
    m_actual_speed_id_map.clear();
    size_t entry = actual_speed_moves.size();
    while (entry > 0) {
        const unsigned int block_id = actual_speed_moves[--entry].move_id;
        assert(block_id < read);
        while (read > block_id + 1)
            place(moves[--read]);
        const GCodeProcessorResult::MoveVertex block_move = moves[--read];
        place(block_move);
        m_actual_speed_id_map.emplace_back(block_id, (unsigned int)write);
        for (; entry > 0 && actual_speed_moves[entry - 1].position.has_value(); --entry) {
            const TimeMachine::ActualSpeedMove& it = actual_speed_moves[entry - 1];
            GCodeProcessorResult::MoveVertex new_move = block_move;
            new_move.time = { 0.0f, 0.0f };
            new_move.position = *it.position;
            new_move.actual_feedrate = it.actual_feedrate;
            new_move.delta_extruder = it.delta_extruder;
            new_move.feedrate = it.feedrate;
            new_move.width = it.width;
            new_move.height = it.height;
            new_move.mm3_per_mm = it.mm3_per_mm;
            new_move.fan_speed = it.fan_speed;
            new_move.temperature = it.temperature;
            new_move.internal_only = true;
            place(new_move);
        }
    }
    assert(read == write);
    moves.insert(moves.end(), m_moves_past_end.begin(), m_moves_past_end.begin() + inserted_actual_speed_moves_count);
    actual_speed_moves.clear();

    // synchronize blocks' move_ids with after moves for actual speed insertion
    std::reverse(m_actual_speed_id_map.begin(), m_actual_speed_id_map.end());
    for (size_t i = 0; i < static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count); ++i) {
        for (GCodeProcessor::TimeBlock& block : m_time_processor.machines[i].blocks) {
            auto it = std::lower_bound(m_actual_speed_id_map.begin(), m_actual_speed_id_map.end(), block.move_id,
                                       [](const std::pair<unsigned int, unsigned int>& entry, unsigned int id) { return entry.first < id; });
            block.move_id = (it != m_actual_speed_id_map.end() && it->first == block.move_id) ?
                                it->second : block.move_id + (unsigned int)inserted_actual_speed_moves_count;
        }
    }
    m_options_z_corrector.on_moves_inserted(m_actual_speed_id_map);
}

void GCodeProcessor::simulate_st_synchronize(float additional_time, EMoveType target_move_type)
{
    calculate_time(m_result, 0, additional_time, target_move_type);
    if (m_flavor == gcfKlipper) {
        // ToolHead overrides the normal look-ahead window with BUFFER_TIME_HIGH
        // at startup and after synchronization: 2 s on legacy, 1 s on modern Klipper.
        for (TimeMachine& machine : m_time_processor.machines) {
            machine.klipper_junction_flush = machine.requested_accel_to_decel >= 0.0f ? 2.0f : 1.0f;
            machine.klipper_queue_priming = true;
        }
    }
}

void GCodeProcessor::update_estimated_times_stats()
{
    auto update_mode = [this](PrintEstimatedStatistics::ETimeMode mode) {
        PrintEstimatedStatistics::Mode& data = m_result.print_statistics.modes[static_cast<size_t>(mode)];
        data.time = get_time(mode);
        data.prepare_time = get_prepare_time(mode);
        data.custom_gcode_times = get_custom_gcode_times(mode, true);
    };

    update_mode(PrintEstimatedStatistics::ETimeMode::Normal);
    if (m_time_processor.machines[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].enabled)
        update_mode(PrintEstimatedStatistics::ETimeMode::Stealth);
    else
        m_result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].reset();

    m_result.print_statistics.volumes_per_color_change  = m_used_filaments.volumes_per_color_change;
    m_result.print_statistics.model_volumes_per_extruder      = m_used_filaments.model_volumes_per_filament;
    m_result.print_statistics.wipe_tower_volumes_per_extruder = m_used_filaments.wipe_tower_volumes_per_filament;
    m_result.print_statistics.support_volumes_per_extruder = m_used_filaments.support_volumes_per_filament;
    m_result.print_statistics.flush_per_filament      = m_used_filaments.flush_per_filament;
    m_result.print_statistics.used_filaments_per_role   = m_used_filaments.filaments_per_role;
    m_result.print_statistics.total_volumes_per_extruder = m_used_filaments.total_volumes_per_filament;
}

double GCodeProcessor::extract_absolute_position_on_axis(Axis axis, const GCodeReader::GCodeLine& line, double area_filament_cross_section)
{
    if (line.has(Slic3r::Axis(axis))) {
        bool is_relative = (m_global_positioning_type == EPositioningType::Relative);
        if (axis == E)
            is_relative |= (m_e_local_positioning_type == EPositioningType::Relative);

        const double lengthsScaleFactor = (m_units == EUnits::Inches) ? double(INCHES_TO_MM) : 1.0;
        double ret = line.precise_value(Slic3r::Axis(axis)) * lengthsScaleFactor;
        // if (axis == E && m_use_volumetric_e)
        //     ret /= area_filament_cross_section;
        return is_relative ? m_start_position[axis] + ret : m_origin[axis] + ret;
    }
    else
        return m_start_position[axis];
}

//BBS: ugly code...
void GCodeProcessor::update_slice_warnings()
{
    m_result.warnings.clear();

    auto get_used_filaments = [this]() {
        std::vector<size_t> used_filaments;
        used_filaments.reserve(m_used_filaments.total_volumes_per_filament.size());
        for (auto item : m_used_filaments.total_volumes_per_filament) {
            used_filaments.push_back(item.first);
        }
        return used_filaments;
    };

    auto used_filaments = get_used_filaments();
    assert(!used_filaments.empty());
    GCodeProcessorResult::SliceWarning warning;
    warning.level = 1;
    if (m_highest_bed_temp != 0) {
        for (size_t i = 0; i < used_filaments.size(); i++) {
            int temperature = get_filament_vitrification_temperature(used_filaments[i]);
            if (temperature != 0 && m_highest_bed_temp >= temperature)
                warning.params.push_back(std::to_string(used_filaments[i]));
        }
    }

    if (!warning.params.empty()) {
        warning.level       = 3;
        warning.msg         = BED_TEMP_TOO_HIGH_THAN_FILAMENT;
        warning.error_code  = "1000C001";
        m_result.warnings.push_back(warning);
    }

    //bbs:HRC checker
    warning.params.clear();
    warning.level=1;

    std::vector<int> nozzle_hrc_lists(m_result.nozzle_type.size(), 0);
    // store the nozzle hrc of each extruder
    for (size_t idx = 0; idx < m_result.nozzle_type.size(); ++idx) {
        nozzle_hrc_lists[idx] = m_result.nozzle_hrc;
        if(nozzle_hrc_lists[idx] <= 0)
            nozzle_hrc_lists[idx] = Print::get_hrc_by_nozzle_type(m_result.nozzle_type[idx]);
    }

    for (size_t idx = 0; idx < used_filaments.size(); ++idx) {
        int filament_hrc = 0;

        if (used_filaments[idx] < m_result.required_nozzle_HRC.size())
            filament_hrc = m_result.required_nozzle_HRC[used_filaments[idx]];

        int filament_extruder_id = used_filaments[idx] < m_filament_maps.size() ? m_filament_maps[used_filaments[idx]] : -1;
        int extruder_hrc = (filament_extruder_id >= 0 && (size_t) filament_extruder_id < nozzle_hrc_lists.size()) ? nozzle_hrc_lists[filament_extruder_id] : 0;

        BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(": Check HRC: filament:%1%, hrc=%2%, extruder:%3%, hrc:%4%") % used_filaments[idx] % filament_hrc % filament_extruder_id % extruder_hrc;

        if (extruder_hrc!=0 && extruder_hrc < filament_hrc)
            warning.params.push_back(std::to_string(used_filaments[idx]));
    }

    if (!warning.params.empty()) {
        warning.level      = 3;
        warning.msg = NOZZLE_HRC_CHECKER;
        warning.error_code = "1000C002";
        m_result.warnings.push_back(warning);
    }

    // bbs:HRC checker
    warning.params.clear();
    warning.level = 1;
    if (!m_result.support_traditional_timelapse) {
        warning.level      = 2;
        warning.msg        = NOT_SUPPORT_TRADITIONAL_TIMELAPSE;
        warning.error_code = "10018003";
        m_result.warnings.push_back(warning);

        // Compatible with older version for A series
        warning.level      = 3;
        warning.error_code = "1000C003";
        m_result.warnings.push_back(warning);
    }

    if (m_result.timelapse_warning_code != 0) {
        if (m_result.timelapse_warning_code & 1) {
            warning.level      = 1;
            warning.msg        = NOT_GENERATE_TIMELAPSE;
            warning.error_code = "10014001";
            m_result.warnings.push_back(warning);
        }
        if ((m_result.timelapse_warning_code >> 1) & 1) {
            warning.level      = 1;
            warning.msg        = NOT_GENERATE_TIMELAPSE;
            warning.error_code = "10014002";
            m_result.warnings.push_back(warning);
        }
        if ((m_result.timelapse_warning_code >> 2) & 1) {
            warning.level      = 2;
            warning.msg        = SMOOTH_TIMELAPSE_WITHOUT_PRIME_TOWER;
            warning.error_code = "10018004";
            m_result.warnings.push_back(warning);
        }
    }

    m_result.warnings.shrink_to_fit();
}

int GCodeProcessor::get_filament_id(bool force_initialize)const
{
    int extruder_id = get_extruder_id(force_initialize);
    if (extruder_id == -1)
        return force_initialize ? 0 : -1;

    if (m_filament_id[extruder_id] == (unsigned char)(-1))
        return force_initialize ? 0 : -1;

    return static_cast<int>(m_filament_id[extruder_id]);
}

int GCodeProcessor::get_last_filament_id(bool force_initialize)const
{
    int extruder_id = get_extruder_id(force_initialize);
    if (extruder_id == -1)
        return force_initialize ? 0 : -1;

    if (m_last_filament_id[extruder_id] == (unsigned char)(-1))
        return force_initialize ? 0 : -1;

    return static_cast<int>(m_last_filament_id[extruder_id]);
}

int GCodeProcessor::get_extruder_id(bool force_initialize)const
{
    if (m_extruder_id == (unsigned char)(-1))
        return force_initialize ? 0 : -1;
    return static_cast<int>(m_extruder_id);
}

} /* namespace Slic3r */
