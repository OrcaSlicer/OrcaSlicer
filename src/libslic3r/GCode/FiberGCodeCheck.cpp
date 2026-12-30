#include "FiberGCodeCheck.hpp"

#include "libslic3r/libslic3r.h"

#include <boost/format.hpp>
#include <fast_float/fast_float.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr double RESTART_LENGTH         = 55.;
constexpr double MIN_RESTART_HEIGHT     = 0.8;
constexpr double MIN_TAIL_LENGTH        = 55.;
constexpr double MAX_TAIL_LENGTH        = 57.5;
constexpr double MIN_LENGTH_BEFORE_CUT  = 20.;
constexpr double JOINT_TOLERANCE        = 0.05;
constexpr double SHARP_TURN             = PI / 12.;
constexpr double MAX_SWING_SPEED        = 8.;
constexpr double MIN_RADIUS             = 2.5;
constexpr double MAX_LONE_CORNER        = 100.5 * PI / 180.;
constexpr double STRAIGHT_BESIDE_CORNER = 5.;
constexpr double MIN_TOOL_CHANGE_LIFT   = 1.;
// Smooth strands: how the fiber is followed, what may go wrong at a swing, and how well the feed has to match.
constexpr double FOLLOW_STEP            = 0.05;
constexpr double MAX_DRAG               = 0.02;
constexpr double MIN_SWING_TURN         = PI / 18.;
constexpr double MAX_FEED_ERROR         = 0.01;
constexpr double MAX_FEED_ERROR_SHARE   = 0.02;
constexpr double MAX_FEED_DRIFT         = 0.05;
constexpr double MAX_FEED_DRIFT_SHARE   = 0.0005;
// G-code coordinates have three decimals.
constexpr double ROUNDING               = 0.001;

using Point2 = std::pair<double, double>;

double distance(const Point2 &a, const Point2 &b) { return std::hypot(b.first - a.first, b.second - a.second); }

double turn_between(const Point2 &a, const Point2 &b)
{
    return std::abs(std::atan2(a.first * b.second - a.second * b.first, a.first * b.first + a.second * b.second));
}

struct Move
{
    size_t                line;
    double                x0, y0, x, y, z;
    double                u, v;
    std::optional<double> p;
    double                speed;
    bool                  after_cut;
    double                length;

    bool   feeds() const { return u > 0. || v > 0.; }
    Point2 direction() const { return {(x - x0) / length, (y - y0) / length}; }
};

struct Strand
{
    size_t                line;
    std::optional<double> budget;
    std::vector<Move>     moves;
    std::vector<size_t>   cut_lines;
    bool                  smooth = false;
};

struct LaidMove
{
    const Move *move;
    Point2      start;
    Point2      end;
};

// A turn of the path and its position along it.
struct Corner
{
    double at;
    double turn;
    size_t line;
};

// Turns that break R9. `length` is the length of the path. Corners of a closed path are repeated on both sides.
std::vector<std::pair<const Corner *, double>> tight_corners(const std::vector<Corner> &corners, double length, bool closed)
{
    std::vector<std::pair<const Corner *, double>> tight;
    size_t first = 0;
    for (size_t i = 0; i < corners.size(); ++i) {
        const Corner &corner = corners[i];
        while (corners[first].at < corner.at - STRAIGHT_BESIDE_CORNER)
            ++first;
        double near = 0., beside = 0.;
        for (size_t j = first; j < corners.size() && corners[j].at <= corner.at + STRAIGHT_BESIDE_CORNER; ++j) {
            if (std::abs(corners[j].at - corner.at) <= 1.)
                near += corners[j].turn;
            if (j != i)
                beside += corners[j].turn;
        }
        const double radius = near > 0. ? 2. / near : std::numeric_limits<double>::infinity();
        const bool   alone  = corner.turn <= MAX_LONE_CORNER && beside < 5. * PI / 180. &&
                           (closed || (corner.at >= STRAIGHT_BESIDE_CORNER && length - corner.at >= STRAIGHT_BESIDE_CORNER));
        if (radius < MIN_RADIUS && !alone && corner.turn >= PI / 180.)
            tight.emplace_back(&corner, near);
    }
    return tight;
}

class Checker
{
public:
    Checker(std::string_view gcode, const FiberHead &head) : m_gcode(gcode), m_head(head) {}

    std::vector<FiberViolation> run()
    {
        read();
        for (const Strand &strand : m_strands)
            check_strand(strand);
        std::stable_sort(m_violations.begin(), m_violations.end(), [](const FiberViolation &a, const FiberViolation &b) {
            return a.line != b.line ? a.line < b.line : a.rule < b.rule;
        });
        return std::move(m_violations);
    }

    std::vector<Point2> smooth_path()
    {
        read();
        return m_strands.empty() ? std::vector<Point2>() : follow(m_strands.front()).points;
    }

private:
    std::string_view            m_gcode;
    const FiberHead             m_head;
    std::vector<Strand>         m_strands;
    std::vector<FiberViolation> m_violations;

    template<class... Args> void check(int rule, bool good, size_t line, const char *format, const Args &...args)
    {
        if (!good)
            m_violations.push_back({rule, line, (boost::format(format) % ... % args).str()});
    }

    static std::optional<double> number(std::string_view text, size_t &pos)
    {
        size_t begin = pos;
        if (begin < text.size() && text[begin] == '+')
            ++begin;
        double     value  = 0.;
        const auto result = fast_float::from_chars(text.data() + begin, text.data() + text.size(), value, fast_float::chars_format::fixed);
        if (result.ec != std::errc())
            return {};
        pos = size_t(result.ptr - text.data());
        return value;
    }

    static std::map<char, double> read_words(std::string_view text)
    {
        std::map<char, double> words;
        for (size_t pos = 0; pos < text.size();) {
            const char letter = text[pos++];
            if (letter < 'A' || letter > 'Z')
                continue;
            size_t at = pos;
            while (at < text.size() && std::isspace((unsigned char) text[at]))
                ++at;
            if (const std::optional<double> value = number(text, at)) {
                words[letter] = *value;
                pos           = at;
            }
        }
        return words;
    }

    static std::string_view trim(std::string_view text)
    {
        while (!text.empty() && std::isspace((unsigned char) text.front()))
            text.remove_prefix(1);
        while (!text.empty() && std::isspace((unsigned char) text.back()))
            text.remove_suffix(1);
        return text;
    }

    // Height in "; LAYER:<number> [<height>]".
    static std::optional<double> layer_height(std::string_view comment)
    {
        constexpr std::string_view prefix = "; LAYER:";
        if (comment.substr(0, prefix.size()) != prefix)
            return {};
        size_t pos = comment.find('[');
        return pos == std::string_view::npos ? std::nullopt : number(comment, ++pos);
    }

    // Follow the machine state, check what needs no strand, and collect the strands.
    void read()
    {
        double                x = 0., y = 0., z = 0., feedrate = 0.;
        std::optional<double> layer, last_extruded_z;
        std::optional<int>    tool;
        bool                  relative = false, in_strand = false;
        size_t                line = 0;
        for (size_t begin = 0; begin < m_gcode.size();) {
            const size_t           end = std::min(m_gcode.find('\n', begin), m_gcode.size());
            const std::string_view raw = trim(m_gcode.substr(begin, end - begin));
            begin                      = end + 1;
            ++line;
            if (!raw.empty() && raw.front() == ';') {
                if (const std::optional<double> height = layer_height(raw))
                    layer = height;
                if (in_strand && raw == SMOOTH_FIBER_TAG)
                    m_strands.back().smooth = true;
                continue;
            }
            const std::string_view code = trim(raw.substr(0, raw.find(';')));
            if (code.empty())
                continue;
            const std::string_view command = code.substr(0, code.find_first_of(" \t"));
            if (command == "G0" || command == "G1" || command == "G2" || command == "G3") {
                const std::map<char, double> words = read_words(code.substr(2));
                const auto word = [&words](char letter, double missing) {
                    const auto it = words.find(letter);
                    return it == words.end() ? missing : it->second;
                };
                const double x0 = x, y0 = y;
                x        = relative ? x + word('X', 0.) : word('X', x);
                y        = relative ? y + word('Y', 0.) : word('Y', y);
                z        = relative ? z + word('Z', 0.) : word('Z', z);
                feedrate = word('F', feedrate);
                Move move{line, x0, y0, x, y, z, word('U', 0.), word('V', 0.), {}, feedrate / 60.,
                          in_strand && !m_strands.back().cut_lines.empty(), std::hypot(x - x0, y - y0)};
                if (words.count('P'))
                    move.p = words.at('P');
                const bool in_plane = words.count('X') || words.count('Y');
                if (in_plane && (move.feeds() || word('E', 0.) > 0.)) {
                    check(1, z > 0. && (!layer || z > *layer - 2. * ROUNDING), line, "extrusion at Z %.3f on layer %.3f", z, layer.value_or(0.));
                    last_extruded_z = z;
                }
                if (words.count('U')) {
                    check(5, move.u >= 0., line, "fiber pulled back by %.3f mm", -move.u);
                    check(12, !tool || *tool == 0, line, "fiber fed while T%d is active", tool.value_or(0));
                    check(2, in_strand, line, "fiber fed outside of a strand");
                    if (move.u > 0. && in_plane) {
                        const double expected = move.u * move.p.value_or(0.);
                        check(11, std::abs(move.v - expected) <= move.u * 0.0006 + 1e-4, line, "V %.5f, but U x P is %.5f", move.v, expected);
                    }
                }
                if (in_strand)
                    m_strands.back().moves.push_back(move);
            } else if (command == "M1001") {
                check(3, !in_strand, line, "the strand before is not closed");
                const std::map<char, double> words = read_words(code.substr(command.size()));
                m_strands.push_back({line, {}, {}, {}, false});
                if (words.count('L'))
                    m_strands.back().budget = words.at('L');
                in_strand = true;
            } else if (command == "M1002") {
                in_strand = false;
            } else if (command == "M2800") {
                if (in_strand)
                    m_strands.back().cut_lines.push_back(line);
            } else if (command == "G90") {
                relative = false;
            } else if (command == "G91") {
                relative = true;
            } else if (command == "SET_EXTRUDER_MODE") {
                check(12, false, line, "SET_EXTRUDER_MODE selects the left extruder in both of its modes");
            } else if (command.size() > 1 && command.front() == 'T' &&
                       std::all_of(command.begin() + 1, command.end(), [](unsigned char c) { return std::isdigit(c); })) {
                const int new_tool = std::atoi(std::string(command.substr(1)).c_str());
                if (tool != new_tool && last_extruded_z)
                    check(12, z - *last_extruded_z >= MIN_TOOL_CHANGE_LIFT, line, "tool change %.2f mm above the last extrusion", z - *last_extruded_z);
                tool = new_tool;
            }
        }
        if (in_strand)
            check(3, false, m_strands.back().line, "strand is not closed");
    }

    // Undo the nozzle lead: where each feeding move lays the fiber.
    std::vector<LaidMove> laid_moves(const std::vector<const Move *> &path) const
    {
        const double extra = m_head.contact_radius_after_cut - m_head.contact_radius;
        // Near the end the nozzle gives up its longer reach, or it would run past the end of the path.
        const auto lead = [this](const Move &move, double left) {
            return move.after_cut && left > m_head.contact_radius_after_cut - JOINT_TOLERANCE ? m_head.contact_radius_after_cut : m_head.contact_radius;
        };
        std::vector<LaidMove> laid;
        double                remaining = 0.;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const Move  &move     = **it;
            const double lead_end = lead(move, remaining);
            // The move that gives up the reach is shorter than the fiber it lays.
            if (lead_end == m_head.contact_radius && lead(move, remaining + move.length + extra) == m_head.contact_radius_after_cut)
                remaining += extra;
            remaining += move.length;
            const double lead_begin = lead(move, remaining);
            const Point2 d          = move.direction();
            laid.push_back({&move, {move.x0 - lead_begin * d.first, move.y0 - lead_begin * d.second},
                            {move.x - lead_end * d.first, move.y - lead_end * d.second}});
        }
        std::reverse(laid.begin(), laid.end());
        return laid;
    }

    void check_joints(const std::vector<LaidMove> &laid, const std::vector<Move> &moves)
    {
        // Speed of the first swing after each feeding move.
        std::map<size_t, double> swing_speeds;
        const Move              *previous = nullptr;
        for (const Move &move : moves)
            if (move.feeds())
                previous = &move;
            else if (previous != nullptr && move.length > 0.)
                swing_speeds.emplace(previous->line, move.speed);
        for (size_t i = 0; i + 1 < laid.size(); ++i) {
            const Move  &a    = *laid[i].move;
            const Move  &b    = *laid[i + 1].move;
            const double turn = turn_between(a.direction(), b.direction());
            // Rounded coordinates leave the direction of a short move, and so the lead, uncertain.
            const double tolerance = JOINT_TOLERANCE + m_head.contact_radius_after_cut * ROUNDING * (1. / a.length + 1. / b.length);
            const double gap       = distance(laid[i + 1].start, laid[i].end);
            check(6, gap <= tolerance, b.line, "fiber path jumps by %.3f mm at a turn of %.0f degrees", gap, turn * 180. / PI);
            const auto swing = swing_speeds.find(a.line);
            if (turn > SHARP_TURN && swing != swing_speeds.end())
                check(7, swing->second <= MAX_SWING_SPEED + 0.01, a.line, "swing through %.0f degrees at %.1f mm/s", turn * 180. / PI, swing->second);
        }
    }

    void check_bends(const std::vector<LaidMove> &laid)
    {
        std::vector<std::pair<Point2, size_t>> points;
        for (const LaidMove &move : laid)
            for (const Point2 &point : {move.start, move.end})
                if (points.empty() || distance(points.back().first, point) > 0.1)
                    points.emplace_back(point, move.move->line);
        std::vector<Corner> corners;
        double              length = 0.;
        for (size_t i = 1; i < points.size(); ++i) {
            const Point2 a{points[i].first.first - points[i - 1].first.first, points[i].first.second - points[i - 1].first.second};
            length += std::hypot(a.first, a.second);
            if (i + 1 < points.size()) {
                const Point2 b{points[i + 1].first.first - points[i].first.first, points[i + 1].first.second - points[i].first.second};
                corners.push_back({length, turn_between(a, b), points[i].second});
            }
        }
        for (const auto &[corner, near] : tight_corners(corners, length, false))
            check(9, false, corner->line, "fiber turns %.0f degrees within 2 mm, a radius of %.1f mm", near * 180. / PI, 2. / near);
    }

    // The fiber of a smooth strand. It is pulled along like a rope as long as the lead.
    struct Followed
    {
        struct Step { const Move *move; double laid; };
        // For every move in the plane up to the last one that feeds.
        std::vector<Step>   steps;
        std::vector<Point2> points;
        std::vector<size_t> lines;
    };

    Followed follow(const Strand &strand) const
    {
        Followed out;
        size_t   first = strand.moves.size(), last = 0;
        double   left = 0.;
        for (size_t i = 0; i < strand.moves.size(); ++i)
            if (const Move &move = strand.moves[i]; move.feeds() && move.length > 0.) {
                first = std::min(first, i);
                last  = i;
                if (move.after_cut)
                    left += move.length;
            }
        if (first == strand.moves.size())
            return out;
        Point2 fiber{strand.moves[first].x0, strand.moves[first].y0};
        out.points.push_back(fiber);
        out.lines.push_back(strand.moves[first].line);
        for (size_t i = first; i <= last; ++i) {
            const Move &move = strand.moves[i];
            if (move.length == 0.)
                continue;
            double    laid  = 0.;
            const int steps = std::max(1, int(std::ceil(move.length / FOLLOW_STEP)));
            for (int step = 1; step <= steps; ++step) {
                if (move.after_cut && move.feeds())
                    left = std::max(0., left - move.length / steps);
                // Near the end the nozzle gives up its longer reach.
                const double reach = !move.after_cut ? m_head.contact_radius :
                                                       m_head.contact_radius + (m_head.contact_radius_after_cut - m_head.contact_radius) *
                                                                                   std::min(1., left / m_head.contact_radius);
                const double share = double(step) / steps;
                const Point2 nozzle{move.x0 + (move.x - move.x0) * share, move.y0 + (move.y - move.y0) * share};
                const double away = distance(fiber, nozzle);
                if (away <= reach)
                    continue;
                const double pull = (away - reach) / away;
                fiber.first += (nozzle.first - fiber.first) * pull;
                fiber.second += (nozzle.second - fiber.second) * pull;
                laid += away - reach;
                if (distance(out.points.back(), fiber) > 0.1) {
                    out.points.push_back(fiber);
                    out.lines.push_back(move.line);
                }
            }
            // A sharp corner is where the nozzle swings.
            if (!move.feeds() && laid <= MAX_DRAG) {
                if (out.points.size() > 1 && distance(out.points.back(), fiber) <= 0.1)
                    out.points.back() = fiber;
                else if (distance(out.points.back(), fiber) > 0.1) {
                    out.points.push_back(fiber);
                    out.lines.push_back(move.line);
                }
            }
            out.steps.push_back({&move, laid});
        }
        if (distance(out.points.back(), fiber) > 1e-6) {
            out.points.push_back(fiber);
            out.lines.push_back(strand.moves[last].line);
        }
        return out;
    }

    // Lengths are those of the fiber itself here, which differ from those of the nozzle on a curve.
    void check_smooth_strand(const Strand &strand)
    {
        const Followed followed = follow(strand);
        double         before = 0., tail = 0., fed = 0.;
        bool           reached = false;
        for (size_t i = 0; i < followed.steps.size(); ++i) {
            const auto* const move = followed.steps[i].move;
            const double      laid = followed.steps[i].laid;
            if (!move->feeds()) {
                // The only moves without feed are the swing at a sharp corner and the longer reach after the cut.
                const auto feeding = [&](size_t j, int step) {
                    for (j += step; j < followed.steps.size(); j += step)
                        if (followed.steps[j].move->feeds())
                            return followed.steps[j].move;
                    return move;
                };
                const double turn = turn_between(feeding(i, -1)->direction(), feeding(i, 1)->direction());
                const bool   reach = move->after_cut && !reached;
                reached |= move->after_cut;
                check(6, laid <= MAX_DRAG, move->line, "the nozzle drags the fiber by %.3f mm without feeding it", laid);
                check(6, reach || turn >= MIN_SWING_TURN, move->line, "the nozzle swings at a turn of only %.1f degrees on a smooth curve", turn * 180. / PI);
                check(7, reach || move->speed <= MAX_SWING_SPEED + 0.01, move->line, "swing through %.0f degrees at %.1f mm/s", turn * 180. / PI, move->speed);
                continue;
            }
            (move->after_cut ? tail : before) += laid;
            if (move->after_cut)
                continue;
            fed += move->u;
            // The first move only brings the nozzle ahead of the start point.
            if (i > 0)
                check(6, std::abs(move->u - laid) <= MAX_FEED_ERROR + MAX_FEED_ERROR_SHARE * laid, move->line, "%.3f mm of fiber fed for %.3f mm of path", move->u, laid);
            check(6, std::abs(fed - before - m_head.contact_radius) <= MAX_FEED_DRIFT + MAX_FEED_DRIFT_SHARE * before, move->line,
                  "%.3f mm of fiber fed for %.3f mm of path since the start", fed - m_head.contact_radius, before);
        }
        check_lengths(strand, before, tail);

        std::vector<Corner> corners;
        double              length = 0.;
        const std::vector<Point2> &points = followed.points;
        for (size_t i = 1; i < points.size(); ++i) {
            const Point2 a{points[i].first - points[i - 1].first, points[i].second - points[i - 1].second};
            length += std::hypot(a.first, a.second);
            if (i + 1 < points.size())
                corners.push_back({length, turn_between(a, {points[i + 1].first - points[i].first, points[i + 1].second - points[i].second}), followed.lines[i]});
        }
        for (const auto &[corner, near] : tight_corners(corners, length, false))
            check(9, false, corner->line, "fiber turns %.0f degrees within 2 mm, a radius of %.1f mm", near * 180. / PI, 2. / near);
    }

    // Lengths of fiber laid before and after the cut.
    void check_lengths(const Strand &strand, double before, double tail)
    {
        check(8, before >= MIN_LENGTH_BEFORE_CUT - JOINT_TOLERANCE, strand.line, "only %.1f mm laid before the cut", std::max(0., before));
        if (!strand.cut_lines.empty())
            check(4, tail >= MIN_TAIL_LENGTH && tail <= MAX_TAIL_LENGTH, strand.cut_lines.front(), "tail of %.1f mm laid after the cut", tail);
        const double announced = before + m_head.cut_distance - m_head.contact_radius_after_cut;
        // Along a curve the rope is not exactly as long as the path it was planned on.
        const double tolerance = JOINT_TOLERANCE + (strand.smooth ? MAX_FEED_DRIFT_SHARE * before : 0.);
        check(10, strand.budget && std::floor(announced - tolerance) <= *strand.budget && *strand.budget <= std::floor(announced + tolerance), strand.line,
              "M1001 announces %.0f mm for a strand of %.2f mm", strand.budget.value_or(0.), announced);
    }

    void check_strand(const Strand &strand)
    {
        const std::vector<Move> &moves = strand.moves;
        std::vector<const Move *> path, standing;
        for (const Move &move : moves) {
            if (move.feeds() && move.length > 0.)
                path.push_back(&move);
            if (move.u > 0. && move.length == 0.)
                standing.push_back(&move);
        }
        const auto first_after = std::find_if(path.begin(), path.end(), [](const Move *move) { return move->after_cut; });

        double fed = 0., restart_z = std::numeric_limits<double>::infinity();
        size_t restarts = 0;
        for (; restarts < standing.size() && (path.empty() || standing[restarts]->line < path.front()->line); ++restarts) {
            fed += standing[restarts]->u;
            restart_z = std::min(restart_z, standing[restarts]->z);
        }
        const size_t restart_line = restarts > 0 ? standing.front()->line : strand.line;
        check(2, std::abs(fed - RESTART_LENGTH) <= 0.5, restart_line, "restart feeds %.2f mm of fiber", fed);
        if (restarts > 0 && first_after != path.begin())
            check(2, restart_z - path.front()->z >= MIN_RESTART_HEIGHT - ROUNDING, restart_line, "restart %.2f mm above the layer", restart_z - path.front()->z);
        if (restarts < standing.size())
            check(13, false, standing[restarts]->line, "%d moves feed fiber without moving the nozzle", standing.size() - restarts);

        check(3, strand.cut_lines.size() == 1, strand.line, "strand has %d cuts", strand.cut_lines.size());
        const auto late = std::find_if(moves.begin(), moves.end(), [](const Move &move) { return move.after_cut && move.u > 0.; });
        if (late != moves.end())
            check(3, false, late->line, "fiber fed after the cut");

        if (strand.smooth) {
            check_smooth_strand(strand);
            return;
        }

        // Up to the cut the fiber laid trails the nozzle by the lead.
        double length_before = 0., tail = 0.;
        for (const Move *move : path)
            (move->after_cut ? tail : length_before) += move->length;
        check_lengths(strand, length_before - m_head.contact_radius, tail);

        std::vector<LaidMove> laid = laid_moves(path);
        // The first move only brings the nozzle ahead of the start point.
        if (laid.size() > 1 && std::abs(path.front()->length - m_head.contact_radius) < JOINT_TOLERANCE)
            laid.erase(laid.begin());
        check_joints(laid, moves);
        check_bends(laid);
    }
};

} // namespace

std::vector<FiberViolation> check_fiber_gcode(std::string_view gcode, const FiberHead &head) { return Checker(gcode, head).run(); }

std::vector<std::pair<double, double>> smooth_fiber_path(std::string_view gcode, const FiberHead &head) { return Checker(gcode, head).smooth_path(); }

bool fiber_path_bends_too_tightly(const std::vector<std::pair<double, double>> &points, bool closed)
{
    const size_t count = points.size();
    if (count < 3)
        return closed;
    std::vector<Corner> corners;
    double              length = 0.;
    const size_t        last   = closed ? count : count - 1;
    for (size_t i = 1; i <= last; ++i) {
        const Point2 &previous = points[i - 1];
        const Point2 &current  = points[i % count];
        length += distance(previous, current);
        if (closed || i + 1 < count) {
            const Point2 &next = points[(i + 1) % count];
            corners.push_back({length, turn_between({current.first - previous.first, current.second - previous.second},
                                                    {next.first - current.first, next.second - current.second}), 0});
        }
    }
    if (closed) {
        // Continue around the seam, so that corners on both sides of it are seen together.
        if (length < 2. * STRAIGHT_BESIDE_CORNER)
            return true;
        const std::vector<Corner> once = corners;
        std::vector<Corner>       around;
        for (const Corner &corner : once)
            if (corner.at > length - STRAIGHT_BESIDE_CORNER)
                around.push_back({corner.at - length, corner.turn, 0});
        around.insert(around.end(), once.begin(), once.end());
        for (const Corner &corner : once)
            if (corner.at < STRAIGHT_BESIDE_CORNER)
                around.push_back({corner.at + length, corner.turn, 0});
        corners = std::move(around);
    }
    return !tight_corners(corners, length, closed).empty();
}

} // namespace Slic3r
