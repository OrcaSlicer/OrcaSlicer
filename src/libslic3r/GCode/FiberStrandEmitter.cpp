#include "FiberStrandEmitter.hpp"
#include "FiberGCodeCheck.hpp"

#include "libslic3r/Exception.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Path positions closer than this are the same position. G-code coordinates have three decimals.
constexpr double PATH_EPSILON = 1e-4;
// A cut or a speed change this close to a point of the path happens at that point, which avoids tiny moves.
constexpr double SNAP_DISTANCE = 0.05;
// On a smooth curve the nozzle turns steadily along each segment. At the end of a longer one it does so on this length.
constexpr double SMOOTH_SEGMENT = 3.;
constexpr double SMOOTH_BLEND   = 0.5;
// Longest chord of a curve. A joint between longer segments is a corner, not part of a wide curve.
constexpr double MAX_CURVE_CHORD = 4.;
// Turns sharper than this drag the fiber sideways and stay below MAX_SWING_SPEED.
constexpr double SHARP_TURN      = PI / 12.;
constexpr double MAX_SWING_SPEED = 8.;
// Shortest full-speed stretch with reduced feed, not counting its first and last tension_length.
constexpr double MIN_TENSION_STRETCH = 5.;

constexpr double TRAVEL_FEEDRATE  = 30000.;
constexpr double LIFT_FEEDRATE    = 600.;
constexpr double RESTART_FEEDRATE = 1500.;
constexpr double PRIME_FEEDRATE   = 600.;
constexpr double FINISH_SPEED     = 9.;

std::string word(char letter, double value, int digits)
{
    std::string number = float_to_string_decimal_point(value, digits);
    if (number.find('.') != std::string::npos) {
        number.erase(number.find_last_not_of('0') + 1);
        if (number.back() == '.')
            number.pop_back();
    }
    return std::string(" ") + letter + (number == "-0" ? "0" : number);
}

std::string xy_words(const Vec2d &p) { return word('X', p.x(), 3) + word('Y', p.y(), 3); }

bool same_gcode_position(const Vec2d &a, const Vec2d &b) { return xy_words(a) == xy_words(b); }

double angle_between(const Vec2d &a, const Vec2d &b) { return std::abs(std::atan2(cross2(a, b), a.dot(b))); }

struct Segment
{
    Vec2d  direction;
    double begin;
    double end;
};

// A stretch of a segment laid with one speed and one fiber feed. Positions are path lengths.
struct Move
{
    size_t segment;
    double begin;
    double end;
    double speed;
    double feed;
};

class StrandWriter
{
public:
    StrandWriter(const FiberStrand &strand, const FiberStrandSettings &settings) : m_strand(strand), m_settings(settings)
    {
        read_centerline();
        m_cut = m_length - settings.tail_length();
        if (m_cut < settings.min_length_before_cut - PATH_EPSILON)
            throw InvalidArgument("Fiber strand of " + float_to_string_decimal_point(m_length, 1) + " mm is shorter than the minimum of " +
                                  float_to_string_decimal_point(settings.min_strand_length(), 1) + " mm");
        const auto nearest = std::min_element(m_segments.begin(), m_segments.end(), [cut = m_cut](const Segment &a, const Segment &b) {
            return std::abs(a.end - cut) < std::abs(b.end - cut);
        });
        if (std::abs(nearest->end - m_cut) < SNAP_DISTANCE)
            m_cut = nearest->end;
        plan_moves();
    }

    FiberStrandGCode write()
    {
        write_start();
        bool cut = false;
        for (const Move &move : m_moves) {
            if (!cut && move.begin >= m_cut - PATH_EPSILON) {
                write_cut();
                cut = true;
            }
            write_move(move, cut);
        }
        write_finish();
        return {std::move(m_gcode), m_nozzle};
    }

private:
    const FiberStrand         &m_strand;
    const FiberStrandSettings &m_settings;
    std::vector<Vec2d>         m_points;
    std::vector<Segment>       m_segments;
    std::vector<Move>          m_moves;
    double                     m_length = 0.;
    double                     m_cut    = 0.;
    std::string                m_gcode;
    Vec2d                      m_nozzle = Vec2d::Zero();
    double                     m_feedrate = 0.;

    void read_centerline()
    {
        for (const Vec2d &point : m_strand.centerline) {
            if (!point.allFinite())
                throw InvalidArgument("Fiber strand has an invalid coordinate");
            if (m_points.empty()) {
                m_points.emplace_back(point);
                continue;
            }
            const Vec2d  step   = point - m_points.back();
            const double length = step.norm();
            if (length < PATH_EPSILON)
                continue;
            m_segments.push_back({step / length, m_length, m_length + length});
            m_length += length;
            m_points.emplace_back(point);
        }
        if (m_segments.empty())
            throw InvalidArgument("Fiber strand has no length");
    }

    // Speed through the joint after segment i.
    double joint_speed(size_t i) const
    {
        const Segment &a         = m_segments[i];
        const Segment &b         = m_segments[i + 1];
        const bool     after_cut = a.end >= m_cut - PATH_EPSILON;
        const double   max_speed = after_cut ? m_settings.max_speed_after_cut : m_settings.max_speed;
        const double   turn      = angle_between(a.direction, b.direction);
        if (turn < EPSILON)
            return max_speed;
        // Where a curve begins or ends, the straight line beside it says nothing about its radius.
        const double chord  = std::min({a.end - a.begin, b.end - b.begin, MAX_CURVE_CHORD});
        const double radius = chord / turn;
        double       speed  = std::max(m_settings.curve_speed * radius / m_settings.curve_radius, m_settings.min_speed);
        if (turn > SHARP_TURN)
            speed = std::min(speed, MAX_SWING_SPEED);
        return std::min(speed, max_speed);
    }

    // Split the path where speed or fiber feed changes.
    void plan_moves()
    {
        struct SlowZone { double begin, end, speed; };
        std::vector<SlowZone> zones;
        zones.push_back({0., m_settings.start_length, m_settings.start_speed});
        zones.push_back({m_cut, m_cut + m_settings.slow_length, m_settings.min_speed});
        for (size_t i = 0; i + 1 < m_segments.size(); ++i) {
            const double at    = m_segments[i].end;
            const double speed = joint_speed(i);
            if (speed < (at >= m_cut - PATH_EPSILON ? m_settings.max_speed_after_cut : m_settings.max_speed))
                zones.push_back({at, at + m_settings.slow_length, speed});
        }

        std::vector<double> stops{0., m_cut, m_length};
        for (const Segment &segment : m_segments)
            stops.push_back(segment.end);
        // Points of the path come first, so that a zone border next to one is dropped and not the point itself.
        std::vector<double> borders;
        // The nozzle gives up its longer lead close to the end. A stop there would leave a move too short for that,
        // which the nozzle would travel backwards.
        const double last_border = m_length - 2. * m_settings.contact_radius_after_cut + m_settings.contact_radius - SNAP_DISTANCE;
        for (const SlowZone &zone : zones)
            if (zone.end < last_border)
                borders.push_back(zone.end);
        if (m_settings.smooth_curves)
            for (size_t i = 0; i < m_segments.size(); ++i)
                if (const Segment &s = m_segments[i]; s.end - s.begin > SMOOTH_SEGMENT) {
                    if (i > 0 && is_smooth(i - 1))
                        borders.push_back(s.begin + SMOOTH_BLEND);
                    if (i + 1 < m_segments.size() && is_smooth(i))
                        borders.push_back(s.end - SMOOTH_BLEND);
                }
        add_stops(stops, borders);

        // Full-speed stretches before the cut, fed with less fiber at their beginning.
        std::vector<std::pair<double, double>> tensioned;
        if (m_settings.tension_length > 0. && !m_settings.smooth_curves) {
            double begin = 0.;
            borders.clear();
            for (size_t i = 0; i + 1 < stops.size() && stops[i] < m_cut - PATH_EPSILON; ++i) {
                const bool slow = speed_at(zones, stops[i], stops[i + 1]) < m_settings.max_speed;
                const bool corner = std::any_of(zones.begin(), zones.end(), [&](const SlowZone &z) { return std::abs(z.begin - stops[i + 1]) < PATH_EPSILON; });
                if (slow) {
                    begin = stops[i + 1];
                } else if (corner || stops[i + 1] >= m_cut - PATH_EPSILON) {
                    if (stops[i + 1] - begin >= MIN_TENSION_STRETCH + 2. * m_settings.tension_length) {
                        tensioned.emplace_back(begin, begin + m_settings.tension_length);
                        borders.push_back(begin + m_settings.tension_length);
                    }
                    begin = stops[i + 1];
                }
            }
            add_stops(stops, borders);
        }

        size_t segment = 0;
        for (size_t i = 0; i + 1 < stops.size(); ++i) {
            const double middle = 0.5 * (stops[i] + stops[i + 1]);
            while (segment + 1 < m_segments.size() && middle > m_segments[segment].end)
                ++segment;
            const bool tension = std::any_of(tensioned.begin(), tensioned.end(),
                                             [middle](const auto &range) { return middle > range.first && middle < range.second; });
            m_moves.push_back({segment, stops[i], stops[i + 1], speed_at(zones, stops[i], stops[i + 1]), tension ? m_settings.tension_feed : 1.});
        }
    }

    // Insert the borders that lie on the path and away from an existing stop.
    void add_stops(std::vector<double> &stops, const std::vector<double> &borders) const
    {
        auto sort_unique = [](std::vector<double> &v) {
            std::sort(v.begin(), v.end());
            v.erase(std::unique(v.begin(), v.end(), [](double a, double b) { return b - a < PATH_EPSILON; }), v.end());
        };
        sort_unique(stops);
        std::vector<double> added;
        for (const double border : borders) {
            const auto next = std::lower_bound(stops.begin(), stops.end(), border);
            if (next != stops.end() && next != stops.begin() && *next - border > SNAP_DISTANCE && border - *std::prev(next) > SNAP_DISTANCE)
                added.push_back(border);
        }
        stops.insert(stops.end(), added.begin(), added.end());
        sort_unique(stops);
    }

    template<class Zones> double speed_at(const Zones &zones, double begin, double end) const
    {
        const double middle = 0.5 * (begin + end);
        double       speed  = middle > m_cut ? m_settings.max_speed_after_cut : m_settings.max_speed;
        for (const auto &zone : zones)
            if (middle > zone.begin && middle < zone.end)
                speed = std::min(speed, zone.speed);
        return speed;
    }

    // Distance of the nozzle ahead of the fiber. The longer reach after the cut is given up again where it would
    // carry the nozzle past the end of the path.
    double lead(double position, bool cut) const
    {
        return cut && m_length - position > m_settings.contact_radius_after_cut - PATH_EPSILON ? m_settings.contact_radius_after_cut :
                                                                                                  m_settings.contact_radius;
    }

    // Whether the nozzle goes through the joint after segment i without a swing.
    bool is_smooth(size_t i) const
    {
        return m_settings.smooth_curves && angle_between(m_segments[i].direction, m_segments[i + 1].direction) <= FiberStrandSettings::MAX_SMOOTH_TURN;
    }

    // Direction in which the fiber lies at a position of a segment. Along smooth curves it changes steadily.
    Vec2d direction_at(size_t segment, double position) const
    {
        const Segment &s = m_segments[segment];
        if (!m_settings.smooth_curves)
            return s.direction;
        const auto joint = [this, &s](size_t i, bool smooth) {
            return smooth ? Vec2d((m_segments[i].direction + m_segments[i + 1].direction).normalized()) : s.direction;
        };
        const Vec2d  first  = segment > 0 ? joint(segment - 1, is_smooth(segment - 1)) : s.direction;
        const Vec2d  last   = segment + 1 < m_segments.size() ? joint(segment, is_smooth(segment)) : s.direction;
        const double length = s.end - s.begin, at = std::clamp(position - s.begin, 0., length);
        if (length <= SMOOTH_SEGMENT)
            return (first + (last - first) * (at / length)).normalized();
        if (at < SMOOTH_BLEND)
            return (first + (s.direction - first) * (at / SMOOTH_BLEND)).normalized();
        if (length - at < SMOOTH_BLEND)
            return (last + (s.direction - last) * ((length - at) / SMOOTH_BLEND)).normalized();
        return s.direction;
    }

    Vec2d nozzle_at(size_t segment, double position, bool cut) const
    {
        const Segment &s = m_segments[segment];
        return m_points[segment] + s.direction * (position - s.begin) + direction_at(segment, position) * lead(position, cut);
    }

    void line(const std::string &text) { m_gcode += text + "\n"; }

    std::string feedrate_word(double speed)
    {
        const double feedrate = std::round(speed * 60.);
        if (feedrate == m_feedrate)
            return {};
        m_feedrate = feedrate;
        return word('F', feedrate, 0);
    }

    // Move the nozzle without feeding anything.
    void write_swing(const Vec2d &target, double speed)
    {
        if (!same_gcode_position(target, m_nozzle))
            line("G0" + xy_words(target) + feedrate_word(speed));
        m_nozzle = target;
    }

    void write_deposit(const Vec2d &target, double length, double feed, bool cut, double speed)
    {
        const double matrix = length * m_settings.matrix_ratio * (cut ? m_settings.matrix_factor_after_cut : 1.);
        std::string  text   = "G1" + xy_words(target) + word('V', matrix, 5);
        if (!cut) {
            const double fiber = length * feed;
            text += word('U', fiber, 5);
            if (fiber > 0.)
                text += word('P', matrix / fiber, 5);
        }
        line(text + feedrate_word(speed));
        m_nozzle = target;
    }

    void write_start()
    {
        const Vec2d &start     = m_points.front();
        const Vec2d &direction = m_segments.front().direction;
        const Vec2d  approach  = start - direction * m_settings.approach_distance;

        line("G0" + word('Z', m_strand.print_z + m_settings.lift_height, 3) + word('F', LIFT_FEEDRATE, 0));
        line("G0" + xy_words(approach) + word('F', TRAVEL_FEEDRATE, 0));
        line("M1001" + word('L', std::floor(m_length + PATH_EPSILON), 0));
        if (m_settings.smooth_curves)
            line(SMOOTH_FIBER_TAG);
        line("G1" + word('F', RESTART_FEEDRATE, 0) + word('U', m_settings.restart_length, 3) + " ; Extrude restart");
        line("G0" + xy_words(start) + word('Z', m_strand.print_z, 3) + word('F', TRAVEL_FEEDRATE, 0));
        line("G1" + word('F', PRIME_FEEDRATE, 0) + word('V', m_settings.matrix_prime, 3) + " ; Extrude restart");
        line("G4 P0");
        m_nozzle   = start;
        m_feedrate = PRIME_FEEDRATE;
        // The nozzle runs ahead until the end of the fiber lies on the start point.
        write_deposit(start + direction * m_settings.contact_radius, m_settings.contact_radius, 1., false, m_settings.start_speed);
    }

    void write_move(const Move &move, bool cut)
    {
        // At a corner the nozzle swings around the touchdown point, which stays where it is.
        write_swing(nozzle_at(move.segment, move.begin, cut), move.speed);
        write_deposit(nozzle_at(move.segment, move.end, cut), move.end - move.begin, move.feed, cut, move.speed);
    }

    void write_cut()
    {
        line("; Start to cut");
        line("M2800");
        line("M400");
        // Reach out along the current direction before anything else, also when the cut falls on a corner.
        size_t segment = 0;
        while (segment + 1 < m_segments.size() && m_segments[segment].end < m_cut - PATH_EPSILON)
            ++segment;
        write_swing(nozzle_at(segment, m_cut, true), m_settings.min_speed);
    }

    void write_finish()
    {
        line("; Cutting completed.");
        line("G1" + word('F', PRIME_FEEDRATE, 0) + word('V', -m_settings.matrix_retract, 3) + " ; Retract");
        m_feedrate       = PRIME_FEEDRATE;
        double remaining = std::max(0., m_settings.finish_length - m_settings.contact_radius);
        if (m_strand.closed) {
            // The nozzle already stands a little past the start. Go on from the closest point of the first turn.
            size_t next = 1;
            double best = (m_points.front() - m_nozzle).norm();
            // A strand of several loops ends beside one of its first loops, anywhere along the path.
            const bool   beside = (m_points.front() - m_points.back()).norm() > 0.5 * m_settings.contact_radius;
            const double search = beside ? m_length - 2. * m_settings.finish_length : m_settings.finish_length;
            for (size_t i = 0; i < m_segments.size() && m_segments[i].begin < search; ++i) {
                const Segment &s      = m_segments[i];
                const double   along  = std::clamp((m_nozzle - m_points[i]).dot(s.direction), 0., s.end - s.begin);
                const double   offset = (m_points[i] + s.direction * along - m_nozzle).norm();
                if (offset < best) {
                    best = offset;
                    next = i + 1;
                }
            }
            for (; remaining > PATH_EPSILON && next < m_points.size(); ++next)
                remaining -= iron_towards(m_points[next], remaining);
        } else
            iron_towards(m_nozzle + m_segments.back().direction * remaining, remaining);
        line("M1002");
    }

    double iron_towards(const Vec2d &target, double max_length)
    {
        const Vec2d  step   = target - m_nozzle;
        const double length = step.norm();
        write_swing(length > max_length ? Vec2d(m_nozzle + step * (max_length / length)) : target, FINISH_SPEED);
        return std::min(length, max_length);
    }
};

} // namespace

double fiber_matrix_ratio(double line_width, double layer_height, double fiber_diameter, double filament_diameter, double flow_ratio)
{
    const double matrix_area = line_width * layer_height - 0.25 * PI * fiber_diameter * fiber_diameter;
    return std::max(0., matrix_area) * flow_ratio / (0.25 * PI * filament_diameter * filament_diameter);
}

FiberStrandGCode emit_fiber_strand(const FiberStrand &strand, const FiberStrandSettings &settings)
{
    return StrandWriter(strand, settings).write();
}

} // namespace Slic3r
