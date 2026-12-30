#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Exception.hpp"
#include "libslic3r/GCode/FiberGCodeCheck.hpp"
#include "libslic3r/GCode/FiberStrandEmitter.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"

#include "test_utils.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/fstream.hpp>
#include <Eigen/Cholesky>
#include <Eigen/Core>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <ios>
#include <istream>
#include <iterator>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

struct Move
{
    Vec2d  begin;
    Vec2d  end;
    double z     = 0.;
    double u     = 0.;
    double v     = 0.;
    double speed = 0.;
    bool   after_cut = false;

    double length() const { return (end - begin).norm(); }
    bool   feeds() const { return u > 0. || v > 0.; }
};

// The moves of one strand, from M1001 to M1002, read without any knowledge of how they were made.
struct ParsedStrand
{
    double            budget    = 0.;
    double            restart   = 0.;
    double            restart_z = 0.;
    double            prime     = 0.;
    double            retract   = 0.;
    int               cuts      = 0;
    Vec2d             start     = Vec2d::Zero();
    Vec2d             cut_position = Vec2d::Zero();
    // From landing to the retract, feeding or not.
    std::vector<Move> path;
    // After the retract.
    std::vector<Move> finish;

    std::vector<Move> deposits() const
    {
        std::vector<Move> out;
        std::copy_if(path.begin(), path.end(), std::back_inserter(out), [](const Move &m) { return m.feeds(); });
        return out;
    }
};

std::vector<ParsedStrand> parse_strands(std::istream &in)
{
    std::vector<ParsedStrand> strands;
    Vec2d                     position = Vec2d::Zero();
    double                    z = 0., feedrate = 0.;
    bool                      open = false, landed = false, finishing = false;
    std::string               line;
    while (std::getline(in, line)) {
        if (line.rfind("; thumbnail", 0) == 0)
            break;
        std::istringstream words(line.substr(0, line.find(';')));
        std::string        command, word;
        if (!(words >> command))
            continue;
        if (command == "M1001") {
            words >> word;
            strands.emplace_back();
            strands.back().budget = string_to_double_decimal_point(word.substr(1));
            open                  = true;
            landed = finishing = false;
        } else if (command == "M1002") {
            open = false;
        } else if (command == "M2800" && open) {
            ++strands.back().cuts;
            strands.back().cut_position = position;
        } else if (command == "G0" || command == "G1") {
            Move move;
            move.begin = move.end = position;
            while (words >> word) {
                const double value = string_to_double_decimal_point(word.substr(1));
                switch (word[0]) {
                case 'X': move.end.x() = value; break;
                case 'Y': move.end.y() = value; break;
                case 'Z': z = value; break;
                case 'U': move.u = value; break;
                case 'V': move.v = value; break;
                case 'F': feedrate = value; break;
                default: break;
                }
            }
            position   = move.end;
            move.z     = z;
            move.speed = feedrate / 60.;
            if (!open)
                continue;
            ParsedStrand &strand = strands.back();
            move.after_cut       = strand.cuts > 0;
            if (finishing) {
                strand.finish.push_back(move);
            } else if (!landed) {
                if (move.u > 0.) {
                    strand.restart   = move.u;
                    strand.restart_z = z;
                } else if (move.v > 0.) {
                    strand.prime = move.v;
                    strand.start = position;
                    landed       = true;
                }
            } else if (move.v < 0.) {
                strand.retract = -move.v;
                finishing      = true;
            } else
                strand.path.push_back(move);
        }
    }
    return strands;
}

ParsedStrand emit_and_parse(const FiberStrand &strand, const FiberStrandSettings &settings)
{
    std::istringstream        in(emit_fiber_strand(strand, settings).gcode);
    std::vector<ParsedStrand> strands = parse_strands(in);
    REQUIRE(strands.size() == 1);
    return strands.front();
}

// 60 x 40 mm loop, 200 mm around, that starts in the middle of a long side.
FiberStrand rectangle()
{
    FiberStrand strand;
    strand.centerline = {{30., 0.}, {60., 0.}, {60., 40.}, {0., 40.}, {0., 0.}, {30., 0.}};
    strand.print_z    = 1.;
    strand.closed     = true;
    return strand;
}

double sum(const std::vector<Move> &moves, double (*value)(const Move &))
{
    double total = 0.;
    for (const Move &move : moves)
        total += value(move);
    return total;
}

double fiber(const Move &move) { return move.u; }
double matrix(const Move &move) { return move.v; }
double length(const Move &move) { return move.length(); }

} // namespace

TEST_CASE("A fiber strand is cut before its end and the tail is laid along the rest of the path", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const ParsedStrand        parsed = emit_and_parse(rectangle(), settings);
    const std::vector<Move>   moves  = parsed.deposits();

    CHECK(parsed.cuts == 1);
    // 200 mm of path less the tail puts the cut on the left side, which ends 30 mm before the end of the path.
    // The nozzle runs downwards there, ahead of the fiber.
    const double cut = 200. - settings.tail_length();
    CHECK_THAT(parsed.cut_position.x(), WithinAbs(0., 0.001));
    CHECK_THAT(parsed.cut_position.y(), WithinAbs(170. - cut - settings.contact_radius, 0.001));

    std::vector<Move> before, after;
    for (const Move &move : moves)
        (move.after_cut ? after : before).push_back(move);
    CHECK_THAT(sum(before, fiber), WithinAbs(cut + settings.contact_radius, 0.001));
    CHECK_THAT(sum(before, matrix), WithinAbs((cut + settings.contact_radius) * settings.matrix_ratio, 0.001));
    CHECK_THAT(sum(after, fiber), WithinAbs(0., 1e-9));
    CHECK_THAT(sum(after, matrix), WithinAbs(settings.tail_length() * settings.matrix_ratio * settings.matrix_factor_after_cut, 0.001));
    // The nozzle's own path is shorter by the reach it gains at the cut and gives up at the end.
    CHECK_THAT(sum(after, length), WithinAbs(settings.tail_length() - 0.6, 0.001));

    // The fiber in the head at the cut is what the tail needs, and the part ends where the path ends.
    CHECK_THAT(settings.restart_length + settings.contact_radius, WithinAbs(settings.tail_length(), 1e-9));
    CHECK_THAT(moves.back().end.x(), WithinAbs(30. + settings.contact_radius, 0.001));
    CHECK_THAT(moves.back().end.y(), WithinAbs(0., 0.001));
}

TEST_CASE("A fiber strand restarts above the layer and stays on it from landing to end", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const FiberStrand         strand = rectangle();
    const ParsedStrand        parsed = emit_and_parse(strand, settings);

    CHECK_THAT(parsed.restart, WithinAbs(settings.restart_length, 1e-9));
    CHECK_THAT(parsed.restart_z, WithinAbs(strand.print_z + settings.lift_height, 1e-9));
    CHECK_THAT((parsed.start - strand.centerline.front()).norm(), WithinAbs(0., 1e-9));
    CHECK_THAT(parsed.prime, WithinAbs(settings.matrix_prime, 1e-9));
    CHECK_THAT(parsed.retract, WithinAbs(settings.matrix_retract, 1e-9));
    for (const std::vector<Move> *moves : {&parsed.path, &parsed.finish})
        for (const Move &move : *moves)
            CHECK_THAT(move.z, WithinAbs(strand.print_z, 1e-9));
    // The strand is announced with its length in whole millimeters.
    CHECK_THAT(parsed.budget, WithinAbs(200., 1e-9));
}

TEST_CASE("The nozzle leads the fiber and swings around the touchdown point at corners", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const ParsedStrand        parsed = emit_and_parse(rectangle(), settings);

    // Every joint of the path, and by how much the nozzle leads the fiber there.
    struct Corner { Vec2d point, before, after; double lead; };
    const std::vector<Corner> corners{{{60., 0.}, {1., 0.}, {0., 1.}, settings.contact_radius},
                                      {{60., 40.}, {0., 1.}, {-1., 0.}, settings.contact_radius},
                                      {{0., 40.}, {-1., 0.}, {0., -1.}, settings.contact_radius},
                                      {{0., 0.}, {0., -1.}, {1., 0.}, settings.contact_radius_after_cut}};
    for (const Corner &corner : corners) {
        const Vec2d from = corner.point + corner.before * corner.lead;
        const Vec2d to   = corner.point + corner.after * corner.lead;
        const auto  swing = std::find_if(parsed.path.begin(), parsed.path.end(), [&](const Move &move) {
            return !move.feeds() && (move.begin - from).norm() < 0.002 && (move.end - to).norm() < 0.002;
        });
        INFO("corner " << corner.point.x() << ", " << corner.point.y());
        REQUIRE(swing != parsed.path.end());
        CHECK(swing->speed <= settings.min_speed + 0.01);
    }
}

TEST_CASE("Fiber speed drops at the start, after corners and after the cut", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const std::vector<Move>   moves = emit_and_parse(rectangle(), settings).deposits();

    // The first straight: lead-in and start zone, then full speed up to the corner.
    REQUIRE(moves.size() > 4);
    CHECK_THAT(moves[0].speed, WithinAbs(settings.start_speed, 0.01));
    CHECK_THAT(moves[1].speed, WithinAbs(settings.start_speed, 0.01));
    CHECK_THAT(moves[1].length(), WithinAbs(settings.start_length, 0.002));
    CHECK_THAT(moves[2].speed, WithinAbs(settings.max_speed, 0.01));
    // The second straight begins slowly.
    CHECK_THAT(moves[3].speed, WithinAbs(settings.min_speed, 0.01));
    CHECK_THAT(moves[3].length(), WithinAbs(settings.slow_length, 0.002));
    CHECK_THAT(moves[4].speed, WithinAbs(settings.max_speed, 0.01));

    const auto tail = std::find_if(moves.begin(), moves.end(), [](const Move &move) { return move.after_cut; });
    REQUIRE(tail != moves.end());
    CHECK_THAT(tail->speed, WithinAbs(settings.min_speed, 0.01));
    CHECK_THAT(tail->length(), WithinAbs(settings.slow_length, 0.002));
    for (auto it = tail; it != moves.end(); ++it)
        CHECK(it->speed <= settings.max_speed_after_cut + 0.01);
}

TEST_CASE("A strand is cut on a straight, on a corner and next to one", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const double              offset = GENERATE(-10., -0.3, 0., 0.3, 10.);
    // The corner lies `offset` behind the cut.
    FiberStrand strand;
    strand.centerline = {{0., 0.}, {50., 0.}, {50., settings.tail_length() + offset}};
    strand.print_z    = 0.4;
    const ParsedStrand      parsed = emit_and_parse(strand, settings);
    const std::vector<Move> moves  = parsed.deposits();

    INFO("offset " << offset);
    CHECK(parsed.cuts == 1);
    CHECK_THAT(sum(moves, fiber), WithinAbs(50. + offset + settings.contact_radius, 0.001));
    // Undoing the lead gives back the end of the path.
    CHECK_THAT((moves.back().end - Vec2d(0., settings.contact_radius) - strand.centerline.back()).norm(), WithinAbs(0., 0.002));
    // The head never moves without its path being continuous.
    for (size_t i = 1; i < parsed.path.size(); ++i)
        CHECK_THAT((parsed.path[i].begin - parsed.path[i - 1].end).norm(), WithinAbs(0., 1e-9));
}

// scripts/tests/test_fibre_check.py runs the G-code checker on the same file, which ties the emitter to rules written
// independently of it. After an intended change of the output, update the file and run that test.
TEST_CASE("Emitted strands match the reference file that the G-code checker accepts", "[FiberStrandEmitter]")
{
    // Two straights joined by a half circle of 10 mm radius.
    FiberStrand hairpin;
    hairpin.centerline = {{10., 10.}};
    for (int i = 0; i <= 36; ++i) {
        const double angle = PI * i / 36.;
        hairpin.centerline.emplace_back(50. + 10. * std::sin(angle), 20. - 10. * std::cos(angle));
    }
    hairpin.centerline.emplace_back(10., 30.);
    hairpin.print_z = 1.;

    FiberStrandSettings settings;
    settings.smooth_curves  = GENERATE(false, true);
    const std::string name  = settings.smooth_curves ? "/fibreseek_smooth_strands.gcode" : "/fibreseek_strands.gcode";
    std::string       gcode = "; LAYER:4 [1.000]\nG90\nT0\n";
    for (const FiberStrand &strand : {rectangle(), hairpin})
        gcode += emit_fiber_strand(strand, settings).gcode;
    gcode += "G0 Z6 F600\nT1\nG0 X5 Y5 F30000\nG0 Z1 F600\nG1 X25 Y5 E0.8 F1800\n";

    boost::nowide::ifstream file(std::string(TEST_DATA_DIR) + name, std::ios::binary);
    REQUIRE(file.good());
    std::string expected((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    expected.erase(std::remove(expected.begin(), expected.end(), '\r'), expected.end());
    CHECK(gcode == expected);
}

TEST_CASE("On smooth curves the nozzle never stops feeding", "[FiberStrandEmitter]")
{
    const double radius = GENERATE(3.2, 5., 12., 40.);
    // A straight line, a half circle in steps of 3 degrees and a straight line back.
    FiberStrand hairpin;
    hairpin.centerline = {{-60., 0.}};
    for (int i = 0; i <= 60; ++i)
        hairpin.centerline.emplace_back(radius * std::sin(PI * i / 60.), radius * (1. - std::cos(PI * i / 60.)));
    hairpin.centerline.emplace_back(-60., 2. * radius);
    hairpin.print_z = 1.;
    FiberStrandSettings settings;
    settings.smooth_curves  = true;
    const std::string gcode = emit_fiber_strand(hairpin, settings).gcode;
    INFO("radius " << radius);
    for (const FiberViolation &violation : check_fiber_gcode("; LAYER:4 [1.000]\nG90\nT0\n" + gcode))
        FAIL_CHECK("R" << violation.rule << " line " << violation.line << ": " << violation.text);

    // From the first move that lays fiber to the end of the tail, the only move that does not feed is the reach after the cut.
    const size_t begin = gcode.find(" U1.2 "), end = gcode.find("; Cutting completed.");
    REQUIRE(begin != std::string::npos);
    REQUIRE(end != std::string::npos);
    size_t standstills = 0;
    for (size_t at = gcode.find("\nG0", begin); at < end; at = gcode.find("\nG0", at + 1))
        ++standstills;
    CHECK(standstills == 1);

    // Followed from the moves alone, the fiber lies on the half circle and the lines.
    const auto path = smooth_fiber_path(gcode);
    REQUIRE(path.size() > 100);
    double worst = 0.;
    for (const auto &[x, y] : path) {
        const double off = x > 0. ? std::abs(std::hypot(x, y - radius) - radius) : std::min(std::abs(y), std::abs(y - 2. * radius));
        worst            = std::max(worst, off);
    }
    CHECK(worst < 0.03);
    CHECK(path.front().first < -59.9);
    CHECK(path.back().first < -59.9);
}

TEST_CASE("Smooth curves that are too tight for the fiber are found", "[FiberStrandEmitter]")
{
    FiberStrand hairpin;
    hairpin.centerline = {{-60., 0.}};
    for (int i = 0; i <= 60; ++i)
        hairpin.centerline.emplace_back(2. * std::sin(PI * i / 60.), 2. * (1. - std::cos(PI * i / 60.)));
    hairpin.centerline.emplace_back(-60., 4.);
    hairpin.print_z = 1.;
    FiberStrandSettings settings;
    settings.smooth_curves = true;
    std::set<int> broken;
    for (const FiberViolation &violation : check_fiber_gcode("; LAYER:4 [1.000]\nG90\nT0\n" + emit_fiber_strand(hairpin, settings).gcode))
        broken.insert(violation.rule);
    CHECK(broken == std::set<int>{9});
}

TEST_CASE("Reduced feed on straights lowers the fiber fed and keeps the matrix", "[FiberStrandEmitter]")
{
    FiberStrandSettings     settings;
    const std::vector<Move> plain = emit_and_parse(rectangle(), settings).deposits();
    settings.tension_length       = 2.;
    settings.tension_feed         = 0.5;
    const std::vector<Move> tensioned = emit_and_parse(rectangle(), settings).deposits();

    // Three straights before the cut are long enough, the piece just before the cut on the fourth is too short.
    const double last_piece = 200. - settings.tail_length() - 130.;
    const int    straights  = last_piece - settings.slow_length >= 9. ? 4 : 3;
    CHECK_THAT(sum(plain, fiber) - sum(tensioned, fiber), WithinAbs(straights * 1., 0.001));
    CHECK_THAT(sum(plain, matrix), WithinAbs(sum(tensioned, matrix), 0.001));
}

TEST_CASE("A strand that cannot hold its tail is rejected", "[FiberStrandEmitter]")
{
    const FiberStrandSettings settings;
    const auto straight = [](double length) { return FiberStrand{{{0., 0.}, {length, 0.}}, 0.2, false}; };

    CHECK_NOTHROW(emit_fiber_strand(straight(settings.min_strand_length() + 0.01), settings));
    CHECK_THROWS_AS(emit_fiber_strand(straight(settings.min_strand_length() - 0.01), settings), InvalidArgument);
    CHECK_THROWS_AS(emit_fiber_strand(FiberStrand{}, settings), InvalidArgument);
    CHECK_THROWS_AS(emit_fiber_strand(FiberStrand{{{0., 0.}, {std::numeric_limits<double>::quiet_NaN(), 0.}}, 0.2, false}, settings), InvalidArgument);
}

TEST_CASE("Matrix ratio fills the line around the fiber", "[FiberStrandEmitter]")
{
    // 0.8 x 0.24 mm line, 0.25 mm fiber, 1.75 mm filament, 80 % flow.
    const double line  = 0.8 * 0.24 - PI * 0.125 * 0.125;
    const double ratio = fiber_matrix_ratio(0.8, 0.24, 0.25, 1.75, 0.8);
    CHECK_THAT(ratio * PI * 0.875 * 0.875, WithinAbs(0.8 * line, 1e-9));
    // No room for matrix beside the fiber.
    CHECK_THAT(fiber_matrix_ratio(0.2, 0.2, 0.25, 1.75, 0.8), WithinAbs(0., 1e-9));
}

// ---------------------------------------------------------------------------------------------------------------------
// Round trip against files made by the vendor's slicer. They are not part of the repository. Point
// ORCA_FIBRESEEK_VENDOR_GCODE at a directory of them to run this test.

namespace {

FiberStrandSettings vendor_settings(const nlohmann::json &session)
{
    const nlohmann::json &extruder = session.at("CurrentSessionCSEMs").at(0).at("ExtruderC");
    const nlohmann::json &profile  = session.at("Profile");
    FiberStrandSettings   s;
    s.contact_radius           = extruder.at("NozzleContactRadius");
    s.contact_radius_after_cut = extruder.at("NozzleContactRadiusExtended");
    s.cut_distance             = extruder.at("CutDistance");
    s.restart_length           = extruder.at("FiberRestartLength");
    s.min_length_before_cut    = 0.;
    s.matrix_factor_after_cut  = profile.at("FiberAfterCutExtrusionMultP");
    s.start_speed              = profile.at("FiberStartMaxSpeed");
    s.start_length             = profile.at("FiberStartLength");
    s.max_speed                = profile.at("FiberNormalMaxSpeed");
    s.max_speed_after_cut      = profile.at("FiberFinishMaxSpeed");
    s.min_speed                = profile.at("FiberNormalMinLimitSpeed");
    s.curve_speed              = profile.at("FiberNormalMinSpeed");
    s.curve_radius             = profile.at("FiberMinRadius");
    s.slow_length              = profile.at("FiberSlowLength");
    s.tension_length           = profile.at("FiberTensionLength");
    s.tension_feed             = 0.01 * profile.at("FiberTensionFFeedrate").get<double>();
    return s;
}

// Path length laid by one vendor move, from its matrix feed.
double laid_length(const Move &move, const FiberStrandSettings &s)
{
    return move.v / (s.matrix_ratio * (move.after_cut ? s.matrix_factor_after_cut : 1.));
}

// Undo the nozzle lead. Every vendor move becomes one segment, so its points can be compared afterwards.
//
// The file gives each point of the path twice, seen from the move before and from the move after, but rounded to
// 0.001 mm. On a move of 0.05 mm that rounding turns the direction, and with it the lead, by 0.02 mm. So take a
// first estimate from the longer neighbor and then fit the points to all rounded positions and lengths together.
std::vector<Vec2d> recover_centerline(const ParsedStrand &strand, const std::vector<Move> &deposits, const FiberStrandSettings &s)
{
    struct Observation { Vec2d begin, end; double length, lead_begin, lead_end; };
    double remaining = 0.;
    for (const Move &move : deposits)
        if (move.after_cut)
            remaining += laid_length(move, s);
    std::vector<Observation> observations;
    std::vector<Vec2d>       points{strand.start};
    double                   previous_weight = 0.;
    // The first deposit only brings the nozzle ahead of the start point.
    for (size_t i = 1; i < deposits.size(); ++i) {
        const Move  &move   = deposits[i];
        const double length = laid_length(move, s);
        const auto   lead   = [&](double left) {
            return move.after_cut && left > s.contact_radius_after_cut - 0.01 ? s.contact_radius_after_cut : s.contact_radius;
        };
        const double lead_begin = lead(remaining);
        if (move.after_cut)
            remaining -= length;
        const double lead_end = lead(remaining);
        // Where the lead shrinks by more than the length laid, the nozzle moves backwards.
        const double travel    = length + lead_end - lead_begin;
        const Vec2d  direction = (move.end - move.begin).normalized() * (travel < 0. ? -1. : 1.);
        const double weight    = move.length() * move.length();
        points.back() = (points.back() * previous_weight + (move.begin - direction * lead_begin) * weight) / (previous_weight + weight);
        points.push_back(move.end - direction * lead_end);
        previous_weight = weight;
        observations.push_back({move.begin, move.end, length, lead_begin, lead_end});
    }

    // Gauss-Newton on one point at a time.
    for (int sweep = 0; sweep < 100; ++sweep)
        for (size_t i = 0; i < points.size(); ++i) {
            Matrix2d normal   = Matrix2d::Zero();
            Vec2d    gradient = Vec2d::Zero();
            const auto add = [&](const Observation &seen, const Vec2d &a, const Vec2d &b, bool is_begin) {
                const Vec2d    step      = b - a;
                const double   length    = std::max(step.norm(), 1e-6);
                const Vec2d    direction = step / length;
                const double   sign      = is_begin ? -1. : 1.;
                const Matrix2d turn      = sign / length * (Matrix2d::Identity() - direction * direction.transpose());
                const Matrix2d fixed     = Matrix2d::Identity();
                const Matrix2d none      = Matrix2d::Zero();
                const Matrix2d at_begin  = turn * seen.lead_begin + (is_begin ? fixed : none);
                const Matrix2d at_end    = turn * seen.lead_end + (is_begin ? none : fixed);
                // The positions of the tiniest moves say nothing about their direction.
                const double   weight    = std::min(1., seen.length * seen.length / (0.01 * 0.01));
                normal += weight * (at_begin.transpose() * at_begin + at_end.transpose() * at_end) + direction * direction.transpose();
                gradient += weight * (at_begin.transpose() * (seen.begin - a - direction * seen.lead_begin) +
                                      at_end.transpose() * (seen.end - b - direction * seen.lead_end)) +
                            direction * sign * (seen.length - length);
            };
            if (i > 0)
                add(observations[i - 1], points[i - 1], points[i], false);
            if (i < observations.size())
                add(observations[i], points[i], points[i + 1], true);
            // Damped, as the direction of a tiny move is far from linear in its points.
            normal += 2. * Matrix2d::Identity();
            points[i] += normal.ldlt().solve(gradient);
        }
    return points;
}

// Moves, or whole strands, that match the vendor's within the tolerance for each quantity.
struct Matches
{
    size_t total    = 0;
    size_t position = 0;
    size_t fiber    = 0;
    size_t matrix   = 0;

    void add(bool same_position, bool same_fiber, bool same_matrix)
    {
        ++total;
        position += same_position;
        fiber += same_fiber;
        matrix += same_matrix;
    }
    std::string str() const
    {
        return std::to_string(total) + ": position " + std::to_string(position) + ", U " + std::to_string(fiber) + ", V " + std::to_string(matrix);
    }
};

Matches compare(const std::vector<Move> &theirs, const std::vector<Move> &mine)
{
    Matches matches;
    size_t next = 0;
    for (const Move &move : theirs) {
        // Our moves may be split at other places along the same line.
        const double begin = next < mine.size() ? (mine[next].begin - move.begin).norm() : std::numeric_limits<double>::infinity();
        while (next < mine.size() && move.after_cut && !mine[next].after_cut)
            ++next;
        double       u = 0., v = 0., end = std::numeric_limits<double>::infinity();
        while (next < mine.size() && mine[next].after_cut == move.after_cut && (v == 0. || move.v - v > 0.5 * mine[next].v)) {
            u += mine[next].u;
            v += mine[next].v;
            end = (mine[next].end - move.end).norm();
            ++next;
        }
        matches.add(std::max(begin, end) <= 0.02, std::abs(u - move.u) <= 0.005, std::abs(v - move.v) <= 0.002);
    }
    return matches;
}

} // namespace

TEST_CASE("Strands recovered from vendor G-code are emitted again unchanged", "[FiberStrandEmitter]")
{
    const char *directory = boost::nowide::getenv("ORCA_FIBRESEEK_VENDOR_GCODE");
    if (directory == nullptr || !boost::filesystem::is_directory(directory))
        SKIP("ORCA_FIBRESEEK_VENDOR_GCODE does not name a directory of vendor files");

    Matches moves, whole_strands;
    size_t  cut = 0, budget = 0;
    for (const auto &entry : boost::filesystem::recursive_directory_iterator(directory)) {
        if (entry.path().extension() != ".gcode")
            continue;
        boost::nowide::ifstream file(entry.path().string());
        std::string             line, session;
        while (std::getline(file, line))
            if (line.rfind("; SESSION: ", 0) == 0)
                session = line.substr(11);
        file.clear();
        file.seekg(0);
        const std::vector<ParsedStrand> strands = parse_strands(file);
        if (strands.empty() || session.empty())
            continue;
        FiberStrandSettings settings = vendor_settings(nlohmann::json::parse(session));

        Matches in_file;
        for (const ParsedStrand &vendor : strands) {
            const std::vector<Move> deposits = vendor.deposits();
            REQUIRE(deposits.size() > 1);
            const Move &longest = *std::max_element(deposits.begin(), deposits.end(), [](const Move &a, const Move &b) { return a.u < b.u; });
            settings.matrix_ratio   = longest.v / longest.u;
            settings.matrix_prime   = vendor.prime;
            settings.matrix_retract = vendor.retract;
            FiberStrand strand;
            strand.centerline = recover_centerline(vendor, deposits, settings);
            strand.print_z    = vendor.path.front().z;
            const ParsedStrand ours    = emit_and_parse(strand, settings);
            const Matches      matches = compare(deposits, ours.deposits());
            moves.total += matches.total;
            moves.position += matches.position;
            moves.fiber += matches.fiber;
            moves.matrix += matches.matrix;
            for (Matches *counter : {&in_file, &whole_strands})
                counter->add(matches.position == matches.total, matches.fiber == matches.total, matches.matrix == matches.total);
            cut += (vendor.cut_position - ours.cut_position).norm() <= 0.05;
            budget += vendor.budget == ours.budget;
        }
        WARN(entry.path().filename().string() << ": strands with every move reproduced, of " << in_file.str());
    }
    if (moves.total == 0)
        SKIP("no vendor strands found");
    WARN("moves reproduced, of " << moves.str() << "; strands with every move reproduced, of " << whole_strands.str() << ", cut " << cut << ", budget "
                                 << budget);
    // Counted by move. A strand has over a hundred of them, and the vendor writes some of 0.002 to 0.05 mm whose direction is
    // lost in the rounding of the file.
    CHECK(moves.position >= 0.97 * moves.total);
    CHECK(moves.fiber >= 0.97 * moves.total);
    CHECK(moves.matrix >= 0.97 * moves.total);
    CHECK(cut >= 0.97 * whole_strands.total);
}
