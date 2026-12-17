#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

// A move is one G-code line: a vertex, or the run of vertices an arc is split into.
struct TimelineMoves
{
    std::vector<float>    durations;
    std::vector<uint32_t> last_vertices;
    std::vector<uint8_t>  roles;
    // The filament of each move, from zero; empty when a print knows of one only.
    std::vector<uint8_t>  filaments;
    std::vector<size_t>   layer_first_moves;
    std::vector<float>    layer_z;
};

// A run of the moves of a layer with the same line type, or the same filament.
struct TimelineSpan
{
    uint8_t value{0};
    size_t  first_move{0};
    size_t  end_move{0};
};

// A column of the overview: the layer at its middle, and the longest layer it spans, so that a long layer shows however
// many layers share the column.
struct TimelineOverviewColumn
{
    size_t layer{0};
    double longest{0.0};
};

class TimelineModel
{
public:
    void set(TimelineMoves moves);

    bool   empty() const { return m_moves.durations.empty(); }
    size_t moves_count() const { return m_moves.durations.size(); }
    size_t layers_count() const { return m_moves.layer_first_moves.size(); }
    double total_time() const { return m_ends.empty() ? 0.0 : m_ends.back(); }

    double   move_start(size_t move) const;
    double   move_end(size_t move) const;
    uint8_t  move_filament(size_t move) const { return move < m_moves.filaments.size() ? m_moves.filaments[move] : m_filaments.front(); }
    uint32_t move_last_vertex(size_t move) const { return m_moves.last_vertices[move]; }
    size_t   move_of_vertex(uint32_t vertex) const;
    size_t   move_at_time(double time) const;

    size_t layer_of(size_t move) const;
    size_t layer_at_time(double time) const { return layer_of(move_at_time(time)); }
    size_t layer_first_move(size_t layer) const { return m_moves.layer_first_moves[layer]; }
    size_t layer_last_move(size_t layer) const;
    double layer_start(size_t layer) const { return move_start(layer_first_move(layer)); }
    double layer_end(size_t layer) const { return move_end(layer_last_move(layer)); }
    float  layer_z(size_t layer) const { return m_moves.layer_z[layer]; }
    size_t layer_nearest_z(float z) const;

    double layer_duration(size_t layer) const { return layer_end(layer) - layer_start(layer); }

    std::vector<TimelineSpan> role_spans(size_t layer) const;
    std::vector<TimelineSpan> filament_spans(size_t layer) const;
    // The seconds of each line type in the layer, the longest first.
    std::vector<std::pair<uint8_t, double>> role_times(size_t layer) const;

    // The filaments the print uses, in order; at least one.
    const std::vector<uint8_t>& filaments() const { return m_filaments; }
    bool layer_prints_filament(size_t layer, uint8_t filament) const;

    // Over the whole print, columns wide; empty for no columns or no moves.
    std::vector<TimelineOverviewColumn> overview_columns(size_t columns) const;

private:
    std::vector<TimelineSpan> spans(const std::vector<uint8_t>& values, size_t layer) const;

    TimelineMoves         m_moves;
    std::vector<double>   m_ends;
    std::vector<uint8_t>  m_filaments;
    // The filaments of each layer as bits, for the first 64 filaments.
    std::vector<uint64_t> m_layer_filaments;
};

// The layer a range field names: a whole number is a layer as numbered on screen, from one; a number with a decimal
// point or comma, or with "mm", is a height, taken to the nearest layer.
std::optional<size_t> parse_layer_entry(const std::string& text, const TimelineModel& model);

struct RibbonScaleParams
{
    double pixels_per_second{1.0};
    double clip_min_width{0.0};
    double move_min_width{0.0};
    // A layer whose moves average at least this many pixels shows them one by one.
    double move_detail_width{0.0};
};

// The ribbon's axis is time, except that no clip is narrower than the clip minimum and, where
// a layer shows its moves, no move is narrower than the move minimum.
class RibbonScale
{
public:
    void build(const TimelineModel &model, const RibbonScaleParams &params);

    double width() const { return m_move_x.empty() ? 0.0 : m_move_x.back(); }
    double x_of_time(double time) const;
    double time_at_x(double x) const;
    size_t move_at_x(double x) const;
    double move_x(size_t move) const { return m_move_x[move]; }
    double move_width(size_t move) const { return m_move_x[move + 1] - m_move_x[move]; }
    double layer_x(size_t layer) const;
    double layer_width(size_t layer) const;
    bool   layer_shows_moves(size_t layer) const { return m_detailed[layer] != 0; }

private:
    const TimelineModel *m_model{nullptr};
    std::vector<double>  m_move_x;
    std::vector<uint8_t> m_detailed;
};

// Where a result is shown, kept across a new result of the same plate.
struct TimelineAnchor
{
    float playhead_z{0.f};
    bool  playhead_at_end{true};
    float in_z{0.f};
    bool  in_at_start{true};
};

class TimelinePosition
{
public:
    size_t playhead() const { return m_playhead; }
    size_t in_layer() const { return m_in_layer; }
    bool   single_layer() const { return m_single_layer; }
    size_t playhead_layer(const TimelineModel &model) const { return model.layer_of(m_playhead); }

    void show_all(const TimelineModel &model);
    void set_playhead(const TimelineModel &model, size_t move);
    void set_in_layer(const TimelineModel &model, size_t layer);
    void reset_in_layer(const TimelineModel &model);
    void set_single_layer(const TimelineModel &model, bool single);

    void step_moves(const TimelineModel &model, long steps);
    void step_layers(const TimelineModel &model, long steps);
    void to_layer_first_move(const TimelineModel &model);
    void to_layer_last_move(const TimelineModel &model);

    TimelineAnchor anchor(const TimelineModel &model) const;
    void           restore(const TimelineModel &model, const TimelineAnchor &anchor);

private:
    size_t m_playhead{0};
    size_t m_in_layer{0};
    bool   m_single_layer{false};
    size_t m_saved_in_layer{0};
};

class TimelinePlayback
{
public:
    static constexpr double MAX_STEP_SECONDS = 0.1;

    bool   playing() const { return m_playing; }
    double time() const { return m_time; }
    double speed() const { return m_speed; }
    void   set_speed(double speed) { m_speed = speed; }

    void start(const TimelineModel &model, TimelinePosition &position);
    void stop() { m_playing = false; }
    void advance(const TimelineModel &model, TimelinePosition &position, double real_seconds);

private:
    bool   m_playing{false};
    double m_speed{1.0};
    double m_time{0.0};
};

// Times, in seconds, of the ruler's divisions: a round step that leaves at least the minimum
// spacing between them.
std::vector<double> time_ruler_divisions(double total_time, double width, double min_spacing);

} // namespace GUI
} // namespace Slic3r
