#include "TimelineModel.hpp"

#include "libslic3r/LocalesUtils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

void TimelineModel::set(TimelineMoves moves)
{
    m_moves = std::move(moves);
    m_ends.resize(m_moves.durations.size());
    double time = 0.0;
    for (size_t i = 0; i < m_moves.durations.size(); ++i) {
        time += std::max(0.f, m_moves.durations[i]);
        m_ends[i] = time;
    }
    m_layer_filaments.assign(layers_count(), 0);
    uint64_t used = 0;
    if (m_moves.filaments.size() == m_moves.durations.size())
        for (size_t l = 0; l < layers_count(); ++l)
            for (size_t m = layer_first_move(l); m <= layer_last_move(l); ++m)
                if (m_moves.filaments[m] < 64) {
                    m_layer_filaments[l] |= uint64_t(1) << m_moves.filaments[m];
                    used |= uint64_t(1) << m_moves.filaments[m];
                }
    m_filaments.clear();
    for (uint8_t f = 0; f < 64; ++f)
        if (used & (uint64_t(1) << f))
            m_filaments.push_back(f);
    if (m_filaments.empty())
        m_filaments.push_back(0);
}

double TimelineModel::move_start(size_t move) const { return move == 0 ? 0.0 : m_ends[move - 1]; }

double TimelineModel::move_end(size_t move) const { return m_ends[move]; }

size_t TimelineModel::move_of_vertex(uint32_t vertex) const
{
    const auto &v  = m_moves.last_vertices;
    const auto  it = std::lower_bound(v.begin(), v.end(), vertex);
    return it == v.end() ? v.size() - 1 : size_t(std::distance(v.begin(), it));
}

size_t TimelineModel::move_at_time(double time) const
{
    const auto it = std::upper_bound(m_ends.begin(), m_ends.end(), time);
    return it == m_ends.end() ? m_ends.size() - 1 : size_t(std::distance(m_ends.begin(), it));
}

size_t TimelineModel::layer_of(size_t move) const
{
    const auto &first = m_moves.layer_first_moves;
    const auto  it    = std::upper_bound(first.begin(), first.end(), move);
    return it == first.begin() ? 0 : size_t(std::distance(first.begin(), it)) - 1;
}

size_t TimelineModel::layer_last_move(size_t layer) const
{
    return layer + 1 < layers_count() ? layer_first_move(layer + 1) - 1 : moves_count() - 1;
}

size_t TimelineModel::layer_nearest_z(float z) const
{
    size_t best = 0;
    for (size_t l = 1; l < layers_count(); ++l)
        if (std::abs(m_moves.layer_z[l] - z) < std::abs(m_moves.layer_z[best] - z))
            best = l;
    return best;
}

std::vector<TimelineSpan> TimelineModel::spans(const std::vector<uint8_t>& values, size_t layer) const
{
    std::vector<TimelineSpan> spans;
    if (values.size() != moves_count())
        return spans;
    const size_t last = layer_last_move(layer);
    for (size_t m = layer_first_move(layer); m <= last; ++m) {
        if (spans.empty() || spans.back().value != values[m])
            spans.push_back({values[m], m, m + 1});
        else
            spans.back().end_move = m + 1;
    }
    return spans;
}

std::vector<TimelineSpan> TimelineModel::role_spans(size_t layer) const { return spans(m_moves.roles, layer); }

std::vector<TimelineSpan> TimelineModel::filament_spans(size_t layer) const { return spans(m_moves.filaments, layer); }

std::vector<std::pair<uint8_t, double>> TimelineModel::role_times(size_t layer) const
{
    std::vector<std::pair<uint8_t, double>> times;
    for (const TimelineSpan& span : role_spans(layer)) {
        const double seconds = move_start(span.end_move) - move_start(span.first_move);
        const auto   it      = std::find_if(times.begin(), times.end(), [&span](const auto& t) { return t.first == span.value; });
        if (it == times.end())
            times.emplace_back(span.value, seconds);
        else
            it->second += seconds;
    }
    std::stable_sort(times.begin(), times.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return times;
}

bool TimelineModel::layer_prints_filament(size_t layer, uint8_t filament) const
{
    return filament < 64 && layer < m_layer_filaments.size() && (m_layer_filaments[layer] & (uint64_t(1) << filament)) != 0;
}

std::vector<TimelineOverviewColumn> TimelineModel::overview_columns(size_t columns) const
{
    std::vector<TimelineOverviewColumn> out;
    if (columns == 0 || empty() || total_time() <= 0.0)
        return out;
    out.reserve(columns);
    const double step = total_time() / double(columns);
    for (size_t i = 0; i < columns; ++i) {
        const size_t first = layer_at_time(step * double(i));
        const size_t last  = layer_at_time(std::max(step * double(i), step * double(i + 1) - 1e-9));
        TimelineOverviewColumn column;
        column.layer = layer_at_time(step * (double(i) + 0.5));
        for (size_t l = first; l <= last; ++l)
            column.longest = std::max(column.longest, layer_duration(l));
        out.push_back(column);
    }
    return out;
}

void RibbonScale::build(const TimelineModel &model, const RibbonScaleParams &params)
{
    m_model = &model;
    m_move_x.assign(model.moves_count() + 1, 0.0);
    m_detailed.assign(model.layers_count(), 0);
    double x = 0.0;
    for (size_t l = 0; l < model.layers_count(); ++l) {
        const size_t first   = model.layer_first_move(l);
        const size_t last    = model.layer_last_move(l);
        const size_t count   = last - first + 1;
        const double natural = (model.layer_end(l) - model.layer_start(l)) * params.pixels_per_second;
        const bool   detailed = natural >= params.move_detail_width * double(count);
        m_detailed[l]         = detailed ? 1 : 0;

        double inner = 0.0;
        for (size_t m = first; m <= last; ++m) {
            const double w = (model.move_end(m) - model.move_start(m)) * params.pixels_per_second;
            inner += detailed ? std::max(w, params.move_min_width) : w;
        }
        const double width = std::max(inner, params.clip_min_width);
        for (size_t m = first; m <= last; ++m) {
            m_move_x[m] = x;
            double w    = (model.move_end(m) - model.move_start(m)) * params.pixels_per_second;
            if (detailed)
                w = std::max(w, params.move_min_width);
            x += inner > 0.0 ? w * width / inner : width / double(count);
        }
    }
    if (!m_move_x.empty())
        m_move_x.back() = x;
}

double RibbonScale::x_of_time(double time) const
{
    if (m_model == nullptr || m_model->empty())
        return 0.0;
    time                = std::clamp(time, 0.0, m_model->total_time());
    const size_t move   = m_model->move_at_time(time);
    const double start  = m_model->move_start(move);
    const double length = m_model->move_end(move) - start;
    const double f      = length > 0.0 ? std::clamp((time - start) / length, 0.0, 1.0) : 1.0;
    return m_move_x[move] + f * move_width(move);
}

size_t RibbonScale::move_at_x(double x) const
{
    if (m_move_x.size() < 2)
        return 0;
    const auto   it   = std::upper_bound(m_move_x.begin(), m_move_x.end() - 1, x);
    const size_t move = it == m_move_x.begin() ? 0 : size_t(std::distance(m_move_x.begin(), it)) - 1;
    return std::min(move, m_move_x.size() - 2);
}

double RibbonScale::time_at_x(double x) const
{
    if (m_model == nullptr || m_model->empty())
        return 0.0;
    const size_t move  = move_at_x(x);
    const double width = move_width(move);
    const double f     = width > 0.0 ? std::clamp((x - m_move_x[move]) / width, 0.0, 1.0) : 1.0;
    return m_model->move_start(move) + f * (m_model->move_end(move) - m_model->move_start(move));
}

double RibbonScale::layer_x(size_t layer) const { return m_move_x[m_model->layer_first_move(layer)]; }

double RibbonScale::layer_width(size_t layer) const
{
    return m_move_x[m_model->layer_last_move(layer) + 1] - layer_x(layer);
}

void TimelinePosition::show_all(const TimelineModel &model)
{
    if (model.empty()) {
        *this = TimelinePosition{};
        return;
    }
    m_playhead       = model.moves_count() - 1;
    m_in_layer       = m_single_layer ? model.layer_of(m_playhead) : 0;
    m_saved_in_layer = 0;
}

void TimelinePosition::set_playhead(const TimelineModel &model, size_t move)
{
    if (model.empty())
        return;
    m_playhead         = std::min(move, model.moves_count() - 1);
    const size_t layer = model.layer_of(m_playhead);
    if (m_single_layer || layer < m_in_layer)
        m_in_layer = layer;
}

void TimelinePosition::set_in_layer(const TimelineModel &model, size_t layer)
{
    if (model.empty())
        return;
    m_single_layer = false;
    m_in_layer     = std::min(layer, model.layer_of(m_playhead));
}

void TimelinePosition::reset_in_layer(const TimelineModel &model) { set_in_layer(model, 0); }

void TimelinePosition::set_single_layer(const TimelineModel &model, bool single)
{
    if (model.empty() || single == m_single_layer)
        return;
    m_single_layer     = single;
    const size_t layer = model.layer_of(m_playhead);
    if (single) {
        m_saved_in_layer = m_in_layer;
        m_in_layer       = layer;
    } else
        m_in_layer = std::min(m_saved_in_layer, layer);
}

void TimelinePosition::step_moves(const TimelineModel &model, long steps)
{
    if (model.empty())
        return;
    const long last = long(model.moves_count()) - 1;
    set_playhead(model, size_t(std::clamp(long(m_playhead) + steps, 0L, last)));
}

void TimelinePosition::step_layers(const TimelineModel &model, long steps)
{
    if (model.empty())
        return;
    const long last  = long(model.layers_count()) - 1;
    const long layer = std::clamp(long(model.layer_of(m_playhead)) + steps, 0L, last);
    set_playhead(model, model.layer_last_move(size_t(layer)));
}

void TimelinePosition::to_layer_first_move(const TimelineModel &model)
{
    if (!model.empty())
        set_playhead(model, model.layer_first_move(model.layer_of(m_playhead)));
}

void TimelinePosition::to_layer_last_move(const TimelineModel &model)
{
    if (!model.empty())
        set_playhead(model, model.layer_last_move(model.layer_of(m_playhead)));
}

TimelineAnchor TimelinePosition::anchor(const TimelineModel &model) const
{
    if (model.empty())
        return {};
    const size_t layer = model.layer_of(m_playhead);
    return {model.layer_z(layer), layer + 1 == model.layers_count(), model.layer_z(m_in_layer), m_in_layer == 0};
}

void TimelinePosition::restore(const TimelineModel &model, const TimelineAnchor &anchor)
{
    if (model.empty()) {
        m_playhead = m_in_layer = m_saved_in_layer = 0;
        return;
    }
    const size_t layer = anchor.playhead_at_end ? model.layers_count() - 1 : model.layer_nearest_z(anchor.playhead_z);
    m_playhead         = model.layer_last_move(layer);
    const size_t in    = anchor.in_at_start ? 0 : std::min(model.layer_nearest_z(anchor.in_z), layer);
    m_saved_in_layer   = in;
    m_in_layer         = m_single_layer ? layer : in;
}

void TimelinePlayback::start(const TimelineModel &model, TimelinePosition &position)
{
    if (model.empty())
        return;
    if (position.playhead() + 1 == model.moves_count()) {
        position.set_playhead(model, model.layer_first_move(position.in_layer()));
        m_time = model.move_start(position.playhead());
    } else
        m_time = model.move_end(position.playhead());
    m_playing = true;
}

void TimelinePlayback::advance(const TimelineModel &model, TimelinePosition &position, double real_seconds)
{
    if (!m_playing || model.empty())
        return;
    // A frame after the preview was hidden, as on another tab, goes on from where it stopped.
    m_time += std::clamp(real_seconds, 0.0, MAX_STEP_SECONDS) * m_speed;
    if (m_time >= model.total_time()) {
        position.set_playhead(model, model.moves_count() - 1);
        m_playing = false;
    } else
        position.set_playhead(model, model.move_at_time(m_time));
}

std::vector<double> time_ruler_divisions(double total_time, double width, double min_spacing)
{
    static constexpr double steps[] = {1,    2,    5,    10,    15,    30,    60,    120,   300,
                                       600,  900,  1800, 3600,  7200,  10800, 21600, 43200, 86400};
    std::vector<double>     ticks;
    if (total_time <= 0.0 || width <= 0.0)
        return {0.0};
    const double min_step = min_spacing * total_time / width;
    double       step     = steps[std::size(steps) - 1];
    for (const double s : steps)
        if (s >= min_step) {
            step = s;
            break;
        }
    while (step < min_step)
        step += 86400;
    for (double t = 0.0; t <= total_time + 1e-6; t += step)
        ticks.push_back(t);
    return ticks;
}

std::optional<size_t> parse_layer_entry(const std::string& text, const TimelineModel& model)
{
    if (model.layers_count() == 0)
        return std::nullopt;
    std::string s;
    for (const char c : text)
        if (!std::isspace(static_cast<unsigned char>(c)))
            s.push_back(c == ',' ? '.' : char(std::tolower(static_cast<unsigned char>(c))));
    bool height = false;
    if (s.size() > 2 && s.compare(s.size() - 2, 2, "mm") == 0) {
        s.resize(s.size() - 2);
        height = true;
    }
    if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789.") != std::string::npos || std::count(s.begin(), s.end(), '.') > 1 ||
        s == ".")
        return std::nullopt;
    height = height || s.find('.') != std::string::npos;
    if (height)
        return model.layer_nearest_z(float(string_to_double_decimal_point(s)));
    const unsigned long layer = std::stoul(s);
    if (layer == 0 || layer > model.layers_count())
        return std::nullopt;
    return size_t(layer - 1);
}

} // namespace GUI
} // namespace Slic3r
