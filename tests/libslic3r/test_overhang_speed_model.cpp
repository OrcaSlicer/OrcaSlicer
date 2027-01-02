#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/CurveModel.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/GCode/OverhangSpeedModel.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Rows = CurveModel::Rows;
using Samples = std::vector<std::pair<double, double>>;

namespace {

// The value of the polyline through the samples at x.
double polyline_at(const Samples& samples, double x)
{
    const auto before = [](double value, const std::pair<double, double>& sample) { return value < sample.first; };
    auto next = std::upper_bound(samples.begin(), samples.end(), x, before);
    if (next == samples.begin()) return samples.front().second;
    if (next == samples.end()) return samples.back().second;
    const auto& [x0, y0] = *(next - 1);
    const auto& [x1, y1] = *next;
    return y0 + (y1 - y0) * (x - x0) / (x1 - x0);
}

// How far the polyline through the samples strays from the curve the editor draws: the model's interpolation through
// the point at 0% and the saved points.
double largest_deviation(const Samples& samples, const OverhangSpeedCurve& curve, double anchor)
{
    std::vector<double> x{0.}, y{anchor};
    x.insert(x.end(), curve.x.begin(), curve.x.end());
    y.insert(y.end(), curve.y.begin(), curve.y.end());
    const auto drawn = OverhangSpeedModel().make_interpolator(x, y);
    double worst = 0.;
    for (int i = 0; i <= 20000; ++i) {
        const double at = i * 0.005;
        worst = std::max(worst, std::abs(polyline_at(samples, at) - drawn(at)));
    }
    return worst;
}

OverhangSpeedCurve read_curve(const std::string& value)
{
    OverhangSpeedCurve curve;
    int point = -2;
    const char* error = read_overhang_speed_curve(value, curve, point);
    INFO(value);
    REQUIRE(error == nullptr);
    return curve;
}

const char* validate(const OverhangSpeedModel& model, const Rows& rows, int& row)
{
    std::vector<double> x, y;
    return model.read_points(rows, x, y, row);
}

std::array<FloatOrPercent, 5> mm_per_s(double s0, double s1, double s2, double s3, double s4)
{
    return {FloatOrPercent{s0, false}, FloatOrPercent{s1, false}, FloatOrPercent{s2, false}, FloatOrPercent{s3, false},
            FloatOrPercent{s4, false}};
}

} // namespace

TEST_CASE("A saved overhang speed curve reads its points and unit", "[OverhangSpeedModel]")
{
    SECTION("percent of the wall speed") {
        const OverhangSpeedCurve curve = read_curve("3.5,100%;10,90%;100,12.5%");
        CHECK(curve.unit == OverhangSpeedUnit::Percent);
        CHECK_THAT(curve.x, Catch::Matchers::Approx(std::vector<double>{3.5, 10, 100}));
        CHECK_THAT(curve.y, Catch::Matchers::Approx(std::vector<double>{100, 90, 12.5}));
    }
    SECTION("millimeters per second, with spaces, line breaks and a closing semicolon") {
        const OverhangSpeedCurve curve = read_curve(" 10 , 50 ;\n100,25;");
        CHECK(curve.unit == OverhangSpeedUnit::MillimetersPerSecond);
        CHECK_THAT(curve.x, Catch::Matchers::Approx(std::vector<double>{10, 100}));
        CHECK_THAT(curve.y, Catch::Matchers::Approx(std::vector<double>{50, 25}));
    }
    SECTION("a blank value has no points") {
        const std::string value = GENERATE(std::string(), std::string(" ; \n"));
        const OverhangSpeedCurve curve = read_curve(value);
        CHECK(curve.x.empty());
        CHECK(curve.y.empty());
    }
}

TEST_CASE("A saved overhang speed curve that breaks a rule names the offending point", "[OverhangSpeedModel]")
{
    const auto [value, expected_point] = GENERATE(table<std::string, int>({
        {"10,50%;100,25", 1},          // one unit for all points
        {"10,abc;100,25", 0},          // a speed that is not a number
        {"10;100,25", 0},              // a point without a speed
        {"10,50,7;100,25", 0},         // more than two numbers
        {"0,50;100,25", 0},            // the point at 0% is not saved
        {"-5,50;100,25", 0},           // a negative overhang
        {"50,50;40,40;100,25", 1},     // overhangs that do not increase
        {"50,50;50,40;100,25", 1},     // two points at one overhang
        {"50,50;90,25", 1},            // the last point is not at 100%
        {"50,50;100,25;120,10", 2},    // an overhang above 100%
        {"50,0;100,25", 0},            // a speed of 0
        {"50,-5;100,25", 0},           // a negative speed
        {"50,1001%;100,25%", 0},       // a speed above the largest one
        {"50,2001;100,25", 0},         // a speed above the largest one
        {"50,nan;100,25", 0},          // a speed that is not finite
    }));
    OverhangSpeedCurve curve = read_curve("30,60%;100,40%");
    int point = -2;
    INFO(value);
    CHECK(read_overhang_speed_curve(value, curve, point) != nullptr);
    CHECK(point == expected_point);
    // The curve stays as it was.
    CHECK(curve.unit == OverhangSpeedUnit::Percent);
    CHECK_THAT(curve.x, Catch::Matchers::Approx(std::vector<double>{30, 100}));
    CHECK_THAT(curve.y, Catch::Matchers::Approx(std::vector<double>{60, 40}));
}

TEST_CASE("The largest overhang speeds are 1000 percent and 2000 mm/s", "[OverhangSpeedModel]")
{
    const auto [saved, unit, largest, above, message] =
        GENERATE(table<std::string, OverhangSpeedUnit, std::string, std::string, std::string>({
            {"50,90%;100,25%", OverhangSpeedUnit::Percent, "1000", "1000.5", "Speeds must be at most 1000%."},
            {"50,90;100,25", OverhangSpeedUnit::MillimetersPerSecond, "2000", "2000.5",
             "Speeds must be at most 2000 mm/s."},
        }));
    INFO(saved);
    const std::string percent = unit == OverhangSpeedUnit::Percent ? "%" : "";
    // A saved curve.
    read_curve("50," + largest + percent + ";100,25" + percent);
    OverhangSpeedCurve curve;
    int point = -2;
    const char* error = read_overhang_speed_curve("50," + above + percent + ";100,25" + percent, curve, point);
    REQUIRE(error != nullptr);
    CHECK(std::string(error) == message);
    CHECK(point == 0);

    // The editor's table and the dragging of a point.
    const OverhangSpeedModel model(saved, 200.);
    REQUIRE(model.unit() == unit);
    const std::string anchor = model.format_point_number(model.anchor());
    int row = -2;
    CHECK(validate(model, {{"0", anchor}, {"50", largest}, {"100", "25"}}, row) == nullptr);
    error = validate(model, {{"0", anchor}, {"50", above}, {"100", "25"}}, row);
    REQUIRE(error != nullptr);
    CHECK(std::string(error) == message);
    CHECK(row == 1);
    const CurveView bounds = model.drag_bounds(1, {0, 50, 100}, {model.anchor(), 90, 25}, {0, 100, 0, 5000});
    CHECK(model.format_point_number(bounds.max_y) == largest);
}

TEST_CASE("An overhang speed curve without points keeps the wall speed at 0 percent only", "[OverhangSpeedModel]")
{
    Samples samples = sample_overhang_speed_curve(OverhangSpeedCurve{}, 80., 0.1);
    REQUIRE(samples.size() == 1);
    CHECK_THAT(samples.front().first, WithinAbs(0., 1e-9));
    CHECK_THAT(samples.front().second, WithinAbs(80., 1e-9));

    // Slicing uses the five overhang speeds for fewer than two samples.
    const std::string blank = GENERATE(std::string(), std::string(" ; \n"));
    OverhangSpeedCurves curves;
    CHECK(curves.samples(blank, 80.).points.size() == 1);
}

TEST_CASE("Overhang speed curve samples follow the editor's curve within the tolerance", "[OverhangSpeedModel]")
{
    const auto [value, anchor, tolerance] = GENERATE(table<std::string, double, double>({
        {"3.5,100%;10,90%;25,80%;50,60%;75,40%;87,20%;100,12.5%", 100., 0.1},
        {"5,120%;10,90%;100,50%", 100., 0.1},       // a speed-up before the slowdown
        {"1,98%;2,90%;4,95%;8,60%;100,20%", 100., 0.05},
        {"50,40;100,20", 200., 0.25},                // mm/s, from the wall speed
    }));
    INFO(value);
    const OverhangSpeedCurve curve = read_curve(value);
    const auto samples = sample_overhang_speed_curve(curve, anchor, tolerance);
    REQUIRE(samples.size() >= curve.x.size() + 1);
    CHECK(samples.size() < 2000);
    CHECK_THAT(samples.front().first, WithinAbs(0., 1e-9));
    CHECK_THAT(samples.front().second, WithinAbs(anchor, 1e-9));
    CHECK_THAT(samples.back().first, WithinAbs(100., 1e-9));
    CHECK_THAT(samples.back().second, WithinAbs(curve.y.back(), 1e-9));
    for (size_t i = 1; i < samples.size(); ++i)
        CHECK(samples[i - 1].first < samples[i].first);
    for (size_t i = 0; i < curve.x.size(); ++i) {
        INFO("point " << i);
        // A sample of its own, not only a polyline that passes close by.
        const std::pair<double, double> point{curve.x[i], curve.y[i]};
        CHECK(std::find(samples.begin(), samples.end(), point) != samples.end());
    }
    CHECK(largest_deviation(samples, curve, anchor) <= tolerance);
}

TEST_CASE("Overhang speed curve samples stay between the speeds of the points around them", "[OverhangSpeedModel]")
{
    const OverhangSpeedCurve curve = read_curve("5,120%;10,90%;30,95%;100,50%");
    const auto samples = sample_overhang_speed_curve(curve, 100., 0.1);
    REQUIRE(samples.size() > curve.x.size());
    std::vector<double> x{0.}, y{100.};
    x.insert(x.end(), curve.x.begin(), curve.x.end());
    y.insert(y.end(), curve.y.begin(), curve.y.end());
    for (const auto& [at, speed] : samples) {
        const size_t next = std::max<size_t>(1, std::lower_bound(x.begin(), x.end(), at) - x.begin());
        const size_t i = std::min(next, x.size() - 1);
        INFO("sample at " << at);
        CHECK(speed >= std::min(y[i - 1], y[i]) - 1e-9);
        CHECK(speed <= std::max(y[i - 1], y[i]) + 1e-9);
    }
}

TEST_CASE("An overhang speed curve stays at the wall speed up to a point at the wall speed", "[OverhangSpeedModel]")
{
    const OverhangSpeedCurve curve = read_curve("3.5,100%;10,60%;100,20%");
    const auto samples = sample_overhang_speed_curve(curve, 100., 0.1);
    REQUIRE(samples.size() > curve.x.size());
    for (const auto& [at, speed] : samples)
        if (at <= 3.5) {
            INFO("sample at " << at);
            CHECK_THAT(speed, WithinAbs(100., 1e-9));
        }
    CHECK(polyline_at(samples, 3.6) < 100.);
}

TEST_CASE("Overhang speed curve sampling ends with no tolerance and with points a few ULPs apart", "[OverhangSpeedModel]")
{
    const auto [value, tolerance, largest_count] = GENERATE(table<std::string, double, size_t>({
        {"50,40%;100,20%", 0., 2 * 1024 + 1},
        {"50,100%;50.00000000000003,10%;100,20%", 0.1, 3 * 1024 + 1},
    }));
    INFO(value);
    const OverhangSpeedCurve curve = read_curve(value);
    REQUIRE(curve.x[1] > curve.x[0]);
    const auto samples = sample_overhang_speed_curve(curve, 100., tolerance);
    CHECK(samples.size() <= largest_count);
    for (size_t i = 1; i < samples.size(); ++i)
        CHECK(samples[i - 1].first < samples[i].first);
}

TEST_CASE("Slicing samples an overhang speed curve from the wall speed in its unit", "[OverhangSpeedModel]")
{
    // Speeds print in whole mm/s, so slicing strays from the drawn curve by half of that at most, also at a wall speed
    // of 1000mm/s, and does not follow it with hundreds of samples either.
    const auto [value, unit, wall_speed] = GENERATE(table<std::string, OverhangSpeedUnit, double>({
        {"5,120%;10,90%;100,50%", OverhangSpeedUnit::Percent, 1000.},
        {"5,96;10,72;100,40", OverhangSpeedUnit::MillimetersPerSecond, 80.},
        {"5,1200;10,900;100,500", OverhangSpeedUnit::MillimetersPerSecond, 1000.},
    }));
    INFO(value);
    OverhangSpeedCurves curves;
    const OverhangSpeedCurves::Samples samples = curves.samples(value, wall_speed);
    CHECK(samples.unit == unit);
    REQUIRE(samples.points.size() > 1);
    CHECK(samples.points.size() < 200);
    const bool   percent = unit == OverhangSpeedUnit::Percent;
    const double anchor  = percent ? 100. : wall_speed;
    CHECK_THAT(samples.points.front().second, WithinAbs(anchor, 1e-9));
    CHECK_THAT(samples.last_span_start, WithinAbs(10., 1e-9));
    CHECK(curves.samples(percent ? "100,50%" : "100,50", wall_speed).last_span_start == 0.);
    CHECK(largest_deviation(samples.points, read_curve(value), anchor) * (percent ? wall_speed / 100. : 1.) <= 0.5);
}

TEST_CASE("Slicing samples an overhang speed curve in mm/s again for each wall speed", "[OverhangSpeedModel]")
{
    OverhangSpeedCurves curves;
    const auto start = [&curves](const std::string& value, double wall_speed) {
        const OverhangSpeedCurves::Samples samples = curves.samples(value, wall_speed);
        REQUIRE_FALSE(samples.points.empty());
        return samples.points.front().second;
    };
    // More wall speeds than slicing keeps the samples of.
    for (int i = 0; i < 300; ++i) {
        const double wall_speed = 20. + i;
        CHECK_THAT(start("10,40;100,20", wall_speed), WithinAbs(wall_speed, 1e-9));
    }
    CHECK_THAT(start("10,40;100,20", 50.), WithinAbs(50., 1e-9));
    // A curve in % starts at 100% whatever the wall speed.
    const OverhangSpeedCurves::Samples slow = curves.samples("10,40%;100,20%", 50.);
    const OverhangSpeedCurves::Samples fast = curves.samples("10,40%;100,20%", 70.);
    REQUIRE_FALSE(slow.points.empty());
    CHECK_THAT(slow.points.front().second, WithinAbs(100., 1e-9));
    CHECK(fast.points == slow.points);
}

TEST_CASE("Slicing has no samples of an overhang speed curve in mm/s for a wall speed that is not finite",
          "[OverhangSpeedModel]")
{
    // As for a path without flow, whose wall speed is that of the volumetric limit.
    const double wall_speed =
        GENERATE(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity());
    INFO("wall speed " << wall_speed);
    OverhangSpeedCurves curves;
    CHECK(curves.samples("10,40;100,20", wall_speed).points.empty());
    const OverhangSpeedCurves::Samples samples = curves.samples("10,40;100,20", 50.);
    REQUIRE_FALSE(samples.points.empty());
    CHECK_THAT(samples.points.front().second, WithinAbs(50., 1e-9));
    // A curve in % starts at 100% whatever the wall speed.
    CHECK(curves.samples("10,40%;100,20%", wall_speed).points.size() >= 3);
}

TEST_CASE("An overhang speed curve has at most 50 points, counting the one at 0 percent", "[OverhangSpeedModel]")
{
    // A saved value of count points, the last at 100%.
    const auto saved = [](int count) {
        std::string value;
        for (int i = 1; i < count; ++i)
            value += std::to_string(i) + ",50%;";
        return value + "100,50%";
    };
    CHECK(read_curve(saved(49)).x.size() == 49);
    OverhangSpeedCurves curves;
    REQUIRE_THROWS_MATCHES(curves.samples(saved(50), 60.), SlicingError,
                           Catch::Matchers::Message(
                               "Overhang speed model: Table row 51: The curve contains too many points. [100,50%]"));

    // The editor's table of count rows, the point at 0% first.
    const auto table_rows = [](int count) {
        Rows rows{{"0", "100"}};
        for (int i = 1; i < count - 1; ++i)
            rows.push_back({std::to_string(i), "50"});
        rows.push_back({"100", "50"});
        return rows;
    };
    const OverhangSpeedModel model("10,90%;100,50%", 200.);
    int row = -2;
    CHECK(validate(model, table_rows(50), row) == nullptr);
    const char* error = validate(model, table_rows(51), row);
    REQUIRE(error != nullptr);
    CHECK(std::string(error) == "The curve contains too many points.");
    CHECK(row == 50);
}

TEST_CASE("Slicing stops at an overhang speed curve that does not read, naming the row of the editor's table",
          "[OverhangSpeedModel]")
{
    // The first row of the table is the locked point at 0%, so the second saved point is the third row.
    const auto [value, message] = GENERATE(table<std::string, std::string>({
        {"10,50%;90,40%", "Table row 3: The last overhang must be 100%. [90,40%]"},
        {"10,50%; abc ", "Table row 3: Each point must be an overhang and a speed separated by a comma. [abc]"},
        {"10,50%;100,40", "Table row 3: All speeds must be in % or all in mm/s. [100,40]"},
        // A saved point at 0% is that first row.
        {"0,50;100,40", "Table row 1: The first point is the wall speed at 0% overhang and cannot be changed. [0,50]"},
        {"0,50;100,x", "Table row 2: Enter a finite number in each cell. [100,x]"},
    }));
    INFO(value);
    OverhangSpeedCurves curves;
    REQUIRE_THROWS_MATCHES(curves.samples(value, 60.), SlicingError,
                           Catch::Matchers::Message("Overhang speed model: " + message));
}

TEST_CASE("An overhang speed model shows the point at 0 percent first and saves only the others", "[OverhangSpeedModel]")
{
    SECTION("percent") {
        const OverhangSpeedModel model("10,90%;100,50%", 200.);
        CHECK(model.unit() == OverhangSpeedUnit::Percent);
        CHECK_THAT(model.anchor(), WithinAbs(100., 1e-9));
        CHECK(model.rows() == Rows{{"0", "100"}, {"10", "90"}, {"100", "50"}});
    }
    SECTION("millimeters per second at the wall speed") {
        const OverhangSpeedModel model("10,90;100,50", 200.);
        CHECK(model.unit() == OverhangSpeedUnit::MillimetersPerSecond);
        CHECK_THAT(model.anchor(), WithinAbs(200., 1e-9));
        CHECK(model.rows() == Rows{{"0", "200"}, {"10", "90"}, {"100", "50"}});
    }
    SECTION("millimeters per second with no known wall speed start flat") {
        const OverhangSpeedModel model("10,90;100,50", 0.);
        CHECK_THAT(model.anchor(), WithinAbs(90., 1e-9));
        const Rows rows = model.rows();
        REQUIRE_FALSE(rows.empty());
        CHECK(rows.front() == CurveModel::Row{"0", "90"});
    }
    SECTION("a blank value") {
        const OverhangSpeedModel model("", 200.);
        CHECK(model.rows().empty());
        CHECK(model.value().empty());
        CHECK(model.empty_message() != nullptr);
    }
}

TEST_CASE("An unchanged overhang speed model gives back the value it read", "[OverhangSpeedModel]")
{
    const std::string value = GENERATE(std::string(" 10 , 90% ;100,50%;"), std::string("10,90;\n100,50"));
    // 0: the wall speed is not known.
    const double wall_speed = GENERATE(200., 0.);
    CAPTURE(value, wall_speed);
    OverhangSpeedModel model(value, wall_speed);
    model.accept_rows(model.rows());
    CHECK_FALSE(model.is_modified());
    CHECK(model.value() == value);
}

TEST_CASE("An overhang speed model rewrites a saved value that slicing rejects but its rows hide", "[OverhangSpeedModel]")
{
    const auto [value, expected] = GENERATE(table<std::string, std::string>({
        {"10,50;100,25%", "10,50;100,25"},  // a point in the other unit
        {"10,50,7;100,25", "10,50;100,25"}, // a third field
        {"0,50;10,40;100,25", "10,40;100,25"}, // the point at 0%
    }));
    INFO(value);
    const OverhangSpeedModel model(value, 200.);
    int row = -2;
    CHECK(validate(model, model.rows(), row) == nullptr);
    CHECK(model.is_modified());
    CHECK(model.value() == expected);
    read_curve(model.value());
}

TEST_CASE("Switching the unit modifies an overhang speed model even when its rows read the same", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,90%;100,50%", 100.);
    Rows rows = model.rows();
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(rows == model.rows());
    model.accept_rows(rows);
    CHECK(model.is_modified());
    CHECK(model.value() == "10,90;100,50");
}

TEST_CASE("An edited overhang speed model saves its points in its unit", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,90%;100,50%", 200.);
    model.accept_rows({{"0", "100"}, {"10", "60,5"}, {"55", "40"}, {"100", "50"}});
    CHECK(model.is_modified());
    CHECK(model.value() == "10,60.5%;55,40%;100,50%");
    model.accept_rows({});
    CHECK(model.value().empty());

    OverhangSpeedModel absolute("10,90;100,50", 200.);
    absolute.accept_rows({{"0", "200"}, {"20", "90"}, {"100", "50"}});
    CHECK(absolute.value() == "20,90;100,50");
}

TEST_CASE("Overhang speed model validation names the row that breaks a rule", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel model("10,90%;100,50%", 200.);
    int row = -2;
    CHECK(validate(model, {{"0", "100"}, {"10", "90"}, {"100", "50"}}, row) == nullptr);
    CHECK(validate(model, {}, row) == nullptr);

    const auto [rows, expected_row] = GENERATE(table<Rows, int>({
        {{{"0", "100"}}, 0},                                  // a lone point
        {{{"1", "100"}, {"100", "50"}}, 0},                   // the first point is not at 0%
        {{{"0", "90"}, {"100", "50"}}, 0},                    // the first point is not at the wall speed
        {{{"0", "100"}, {"60", "90"}, {"50", "80"}, {"100", "50"}}, 2},
        {{{"0", "100"}, {"60", "90"}, {"90", "50"}}, 2},      // the last point is not at 100%
        {{{"0", "100"}, {"60", "0"}, {"100", "50"}}, 1},
        {{{"0", "100"}, {"60", "1000.5"}, {"100", "50"}}, 1},
        {{{"0", "100"}, {"60", "x"}, {"100", "50"}}, 1},
    }));
    CHECK(validate(model, rows, row) != nullptr);
    CHECK(row == expected_row);
}

TEST_CASE("Overhang speed model drag bounds lock the point at 0 percent and the overhang of the last", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel model("10,90%;50,60%;100,50%", 200.);
    const std::vector<double> x{0, 10, 50, 100}, y{100, 90, 60, 50};
    const CurveView view{0, 100, 0, 200};

    const CurveView first = model.drag_bounds(0, x, y, view);
    CHECK_THAT(first.min_x, WithinAbs(0., 1e-12));
    CHECK_THAT(first.max_x, WithinAbs(0., 1e-12));
    CHECK_THAT(first.min_y, WithinAbs(100., 1e-12));
    CHECK_THAT(first.max_y, WithinAbs(100., 1e-12));

    const CurveView last = model.drag_bounds(3, x, y, view);
    CHECK_THAT(last.min_x, WithinAbs(100., 1e-12));
    CHECK_THAT(last.max_x, WithinAbs(100., 1e-12));
    CHECK_THAT(last.min_y, WithinAbs(0.01, 1e-12));
    CHECK_THAT(last.max_y, WithinAbs(200., 1e-12));

    // A point stays a step of the two-decimal grid away from its neighbours.
    const CurveView middle = model.drag_bounds(2, x, y, view);
    CHECK_THAT(middle.min_x, WithinAbs(10.01, 1e-12));
    CHECK_THAT(middle.max_x, WithinAbs(99.99, 1e-12));
    CHECK_THAT(middle.min_y, WithinAbs(0.01, 1e-12));

    std::vector<double> moved_x = x, moved_y = y;
    CurveModel::Row point{"50", "60"};
    REQUIRE(model.move_point(2, 5., 0., view, moved_x, moved_y, point));
    CHECK(moved_x[2] > 10.);
    CHECK(moved_y[2] > 0.);
    int row = -2;
    CHECK(model.validate_points(moved_x, moved_y, row) == nullptr);
}

TEST_CASE("Overhang speed model points use at most two decimals", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel model;
    CHECK(model.format_point_number(3.14159) == "3.14");
    CHECK(model.format_point_number(-0.001) == "0");
    CHECK(model.format_point_number(87.) == "87");
}

TEST_CASE("Overhang speed model rows convert between percent and mm/s through the wall speed", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,90%;100,12.5%", 200.);
    Rows rows = model.rows();
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(model.unit() == OverhangSpeedUnit::MillimetersPerSecond);
    CHECK(model.anchor() == 200.);
    CHECK(rows == Rows{{"0", "200"}, {"10", "180"}, {"100", "25"}});
    model.accept_rows(rows);
    CHECK(model.value() == "10,180;100,25");

    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    CHECK(rows == Rows{{"0", "100"}, {"10", "90"}, {"100", "12.5"}});
    model.accept_rows(rows);
    CHECK_FALSE(model.is_modified());
    CHECK(model.value() == "10,90%;100,12.5%");
}

TEST_CASE("Switching the unit of an overhang speed model there and back keeps its points", "[OverhangSpeedModel]")
{
    // Rounded to two decimals in the other unit, these speeds would come back as others, such as 50 as 50.01.
    const auto [value, wall_speed] = GENERATE(table<std::string, double>({
        {"10,50;50,100.01;100,25", 300.},
        {"10,50.01%;50,33.33%;100,12.34%", 20.},
    }));
    INFO(value);
    OverhangSpeedModel model(value, wall_speed);
    const OverhangSpeedUnit unit = model.unit();
    const OverhangSpeedUnit other = unit == OverhangSpeedUnit::Percent ? OverhangSpeedUnit::MillimetersPerSecond :
                                                                         OverhangSpeedUnit::Percent;
    const Rows before = model.rows();
    Rows rows = before;
    REQUIRE(model.convert_rows(rows, other));
    model.accept_rows(rows);
    SECTION("unchanged") {
        const Rows converted = rows;
        REQUIRE(model.convert_rows(rows, unit));
        CHECK(rows == before);
        model.accept_rows(rows);
        CHECK_FALSE(model.is_modified());
        CHECK(model.value() == value);
        REQUIRE(model.convert_rows(rows, other));
        CHECK(rows == converted);
    }
    SECTION("a changed point converts, the others keep their speeds") {
        rows[2].second = "15";
        REQUIRE(model.convert_rows(rows, unit));
        REQUIRE(rows.size() == before.size());
        CHECK(rows[1] == before[1]);
        CHECK(rows[2].second == (unit == OverhangSpeedUnit::Percent ? "75" : "45"));
        CHECK(rows[3] == before[3]);
    }
}

TEST_CASE("Switching the unit there and back keeps the speed of an overhang typed with a decimal comma",
          "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,50;100,25", 300.);
    Rows rows{{"0", "300"}, {" 12,5", "100.01"}, {"100", "25"}};
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    // Accepted rows have a decimal point.
    model.accept_rows(rows);
    rows = model.rows();
    REQUIRE(rows[1].first == "12.5");
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(rows[1].second == "100.01");
}

TEST_CASE("Switching the unit converts the first row of an overhang speed table without the point at 0 percent",
          "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,90%;100,50%", 200.);
    Rows rows{{"10", "90"}, {"100", "50"}};
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(rows == Rows{{"10", "180"}, {"100", "100"}});
}

TEST_CASE("The point at 0 percent stays the wall speed when rows convert at a wall speed with more decimals",
          "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,90;100,50", 66.666);
    Rows rows = model.rows();
    REQUIRE(rows.front() == CurveModel::Row{"0", "66.67"});
    int row = -2;
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    CHECK(rows.front() == CurveModel::Row{"0", "100"});
    CHECK(validate(model, rows, row) == nullptr);
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(rows.front() == CurveModel::Row{"0", "66.67"});
    CHECK(validate(model, rows, row) == nullptr);
}

TEST_CASE("Overhang speed model rows do not convert without a wall speed or with a broken row", "[OverhangSpeedModel]")
{
    OverhangSpeedModel unknown("10,90%;100,12.5%", 0.);
    Rows rows = unknown.rows();
    CHECK_FALSE(unknown.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(unknown.unit() == OverhangSpeedUnit::Percent);
    CHECK(rows == unknown.rows());

    OverhangSpeedModel broken("10,90%;100,12.5%", 200.);
    Rows broken_rows{{"0", "100"}, {"10", "x"}, {"100", "12.5"}};
    const Rows before = broken_rows;
    CHECK_FALSE(broken.convert_rows(broken_rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(broken.unit() == OverhangSpeedUnit::Percent);
    CHECK(broken_rows == before);
}

TEST_CASE("Overhang speed model defaults and seeds are valid curves in the model's unit", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel percent("", 200., "10,90%;100,50%");
    CHECK(percent.default_rows() == Rows{{"0", "100"}, {"10", "90"}, {"100", "50"}});
    CHECK(percent.seed_rows() == Rows{{"0", "100"}, {"100", "100"}});

    const OverhangSpeedModel absolute("10,90;100,50", 200., "10,90%;100,50%");
    CHECK(absolute.default_rows() == Rows{{"0", "200"}, {"10", "180"}, {"100", "100"}});
    CHECK(absolute.seed_rows() == Rows{{"0", "200"}, {"100", "200"}});

    // Blank defaults, or ones that do not convert, reset to an empty model, which slices with the five ranges.
    const OverhangSpeedModel no_defaults("", 200.);
    CHECK(no_defaults.default_rows().empty());
    CHECK(OverhangSpeedModel("10,90;100,50", 0., "10,90%;100,50%").default_rows().empty());
    OverhangSpeedModel reset("10,90%;100,50%", 200.);
    reset.accept_rows(reset.default_rows());
    CHECK(reset.value().empty());

    // With no known wall speed, the defaults start at the speed of the model's own point at 0%.
    const OverhangSpeedModel unknown_wall("10,90;100,50", 0., "10,120;100,60");
    CHECK(unknown_wall.default_rows() == Rows{{"0", "90"}, {"10", "120"}, {"100", "60"}});

    for (const OverhangSpeedModel* model : {&percent, &absolute, &no_defaults, &unknown_wall}) {
        int row = -2;
        CHECK(validate(*model, model->default_rows(), row) == nullptr);
        CHECK(validate(*model, model->seed_rows(), row) == nullptr);
    }
}

TEST_CASE("An empty overhang speed model takes the unit of its defaults", "[OverhangSpeedModel]")
{
    // So that resetting it saves the defaults as they are. With no known wall speed they start flat.
    const auto [defaults, wall_speed, start] = GENERATE(table<std::string, double, std::string>({
        {"10,90;100,50", 200., "200"},
        {"10,90;100,50", 0., "90"},
        {"10,90%;100,50%", 200., "100"},
    }));
    INFO(defaults << " at " << wall_speed);
    OverhangSpeedModel model("", wall_speed, defaults);
    CHECK_FALSE(model.is_modified());
    CHECK(model.value().empty());
    const Rows rows = model.default_rows();
    REQUIRE(rows.size() == 3);
    CHECK(rows.front() == CurveModel::Row{"0", start});
    int row = -2;
    CHECK(validate(model, rows, row) == nullptr);
    model.accept_rows(rows);
    CHECK(model.value() == defaults);
}

TEST_CASE("The fitted view of an overhang speed curve ends at a short number", "[OverhangSpeedModel]")
{
    // The editor shows it in the fields of the visible range.
    const auto [top, end] = GENERATE(table<double, std::string>({{200., "220"}, {150., "165"}, {95., "104.5"}}));
    CAPTURE(top);
    const OverhangSpeedModel model("10,50;100,50", 40.);
    CHECK(CurveModel::format_number(model.fitted_view({0., 10., 100.}, {40., top, 50.}).max_y) == end);
}

TEST_CASE("The saved text of an overhang speed model pastes into its table", "[OverhangSpeedModel]")
{
    // The saved text leaves out the point at 0%. Speeds without % are in the unit of the table.
    const auto [value, wall_speed, text, expected] = GENERATE(table<std::string, double, std::string, Rows>({
        {"", 200., "10,90%;100,50%", {{"0", "100"}, {"10", "90"}, {"100", "50"}}},
        {"", 200., "10,90;100,50", {{"0", "100"}, {"10", "90"}, {"100", "50"}}},
        {"", 200., "0,100;10,90;100,50", {{"0", "100"}, {"10", "90"}, {"100", "50"}}},
        {"", 200., "100,50 %", {{"0", "100"}, {"100", "50"}}},
        {"50,9;100,5", 200., "10,180;\n100,100;\n", {{"0", "200"}, {"10", "180"}, {"100", "100"}}},
        {"50,9;100,5", 200., "overhang,speed\n10,180\n100,100\n", {{"0", "200"}, {"10", "180"}, {"100", "100"}}},
        {"50,9;100,5", 200., "0,100%;10,90%;100,50%", {{"0", "200"}, {"10", "180"}, {"100", "100"}}},
        {"50,9;100,5", 0., "10,180;100,100", {{"0", "9"}, {"10", "180"}, {"100", "100"}}},
    }));
    INFO(text);
    const OverhangSpeedModel model(value, wall_speed);
    Rows rows;
    int line = -1;
    const char* error = model.read_csv(text, rows, line);
    INFO((error == nullptr ? "" : error));
    REQUIRE(error == nullptr);
    CHECK(rows == expected);
}

TEST_CASE("A text that does not paste into an overhang speed table names its line", "[OverhangSpeedModel]")
{
    const auto [wall_speed, text, message, expected_line] =
        GENERATE(table<double, std::string, std::string, int>({
            {200., "10,180\n5,100\n100,50", "Overhangs must strictly increase.", 2},
            {200., "0,150\n100,50", "The first point is the wall speed at 0% overhang and cannot be changed.", 1},
            {200., "10,180\n90,50", "The last overhang must be 100%.", 2},
            {0., "10,90%\n100,50%", "Enter a finite number in each cell.", 1},
            {200., "10,180\n50,90\n100,50%", "All speeds must be in % or all in mm/s.", 3},
            {200., "10,90%\n100,50", "All speeds must be in % or all in mm/s.", 2},
        }));
    INFO(text);
    const OverhangSpeedModel model("50,9;100,5", wall_speed);
    Rows rows;
    int line = -1;
    const char* error = model.read_csv(text, rows, line);
    REQUIRE(error != nullptr);
    CHECK(std::string(error) == message);
    CHECK(line == expected_line);
    CHECK(rows.empty());
}

TEST_CASE("The overhang speed model's flag fills an empty model and empties one it filled", "[OverhangSpeedModel]")
{
    const std::string ranges = "10,90;100,50", own = "10,80;100,40";
    std::string start;
    SECTION("off again before a save empties the model") {
        CHECK(overhang_speed_model_for_flag("", true, ranges, start, "") == ranges);
        CHECK(start == ranges);
        // The five speeds changed meanwhile.
        CHECK(overhang_speed_model_for_flag(ranges, false, own, start, "").empty());
        CHECK(start.empty());
    }
    SECTION("off keeps a model saved while the flag was on") {
        REQUIRE(overhang_speed_model_for_flag("", true, ranges, start, "") == ranges);
        CHECK(overhang_speed_model_for_flag(ranges, false, ranges, start, ranges) == ranges);
        CHECK(start.empty());
    }
    SECTION("off empties the filled curve where another one is saved") {
        REQUIRE(overhang_speed_model_for_flag("", true, ranges, start, own) == ranges);
        CHECK(overhang_speed_model_for_flag(ranges, false, ranges, start, own).empty());
    }
    SECTION("off empties the curve of the five speeds an undo brought back") {
        CHECK(overhang_speed_model_for_flag(ranges, false, ranges, start, "").empty());
    }
    SECTION("a model of its own stays") {
        CHECK(overhang_speed_model_for_flag(own, true, ranges, start, "") == own);
        CHECK(start.empty());
        CHECK(overhang_speed_model_for_flag(own, false, ranges, start, "") == own);
    }
}

TEST_CASE("An object overrides the process's overhang speed models only while its own differ", "[OverhangSpeedModel]")
{
    const std::string key = "overhang_speed_model";
    const std::string first = "10,90%;100,50%", second = "5,180;100,40", other = "20,70%;100,30%";
    const ConfigOptionStrings process(std::vector<std::string>{first, second});
    ModelConfig object;
    // The models an edit starts from.
    std::vector<std::string> shown;
    const auto edit = [&](const std::vector<std::string>& models) {
        return edit_overhang_speed_model_override(object, process, [&](std::vector<std::string>& own) {
            shown = own;
            own = models;
        });
    };
    const auto override_with = [&](const std::vector<std::string>& models) {
        object.set_key_value(key, new ConfigOptionStrings(models));
    };
    const auto overrides = [&]() {
        const auto* own = dynamic_cast<const ConfigOptionStrings*>(object.option(key));
        return own == nullptr ? std::vector<std::string>() : own->values;
    };

    SECTION("the model of one variant changes and the other stays the process's") {
        CHECK(edit({first, other}));
        CHECK(shown == process.values);
        CHECK(overrides() == std::vector<std::string>{first, other});
    }
    SECTION("no change adds no override") {
        CHECK_FALSE(edit(process.values));
        CHECK_FALSE(object.has(key));
    }
    SECTION("no change leaves an override alone") {
        override_with({first, other});
        const uint64_t before = object.timestamp();
        CHECK_FALSE(edit({first, other}));
        CHECK(shown == std::vector<std::string>{first, other});
        CHECK(overrides() == std::vector<std::string>{first, other});
        CHECK(object.timestamp() == before);
    }
    SECTION("the process's models again drop the override") {
        override_with({first, other});
        CHECK(edit(process.values));
        CHECK_FALSE(object.has(key));
    }
    SECTION("an override that already holds the process's models is dropped") {
        override_with(process.values);
        CHECK(edit(process.values));
        CHECK_FALSE(object.has(key));
    }
    SECTION("an override with one model holds it for every variant, as in slicing") {
        override_with({other});
        CHECK(edit({other, second}));
        CHECK(shown == std::vector<std::string>{other, other});
        CHECK(overrides() == std::vector<std::string>{other, second});
    }
    SECTION("an override with fewer variants takes the process's models for the others") {
        const ConfigOptionStrings wider(std::vector<std::string>{first, second, first});
        override_with({other, other});
        CHECK_FALSE(edit_overhang_speed_model_override(object, wider,
                                                       [&](std::vector<std::string>& own) { shown = own; }));
        CHECK(shown == std::vector<std::string>{other, other, first});
    }
}

TEST_CASE("A curve model undoes and redoes the edits of its rows", "[CurveModel]")
{
    const Rows first{{"0", "100"}, {"100", "50"}}, second{{"0", "100"}, {"10", "90"}, {"100", "50"}},
        third{{"0", "100"}, {"10", "abc"}, {"100", "50"}};
    OverhangSpeedModel model("100,50%", 200.);
    Rows rows{{"untouched", ""}};
    CHECK_FALSE(model.undo_rows(rows));
    model.record_rows(first);
    CHECK_FALSE(model.undo_rows(rows));
    CHECK_FALSE(model.redo_rows(rows));
    CHECK(rows == Rows{{"untouched", ""}});

    model.record_rows(second);
    // A cell that does not read is an edit too.
    model.record_rows(third);
    REQUIRE(model.undo_rows(rows));
    CHECK(rows == second);
    REQUIRE(model.undo_rows(rows));
    CHECK(rows == first);
    CHECK_FALSE(model.undo_rows(rows));
    REQUIRE(model.redo_rows(rows));
    CHECK(rows == second);

    SECTION("redo goes on to the last edit") {
        REQUIRE(model.redo_rows(rows));
        CHECK(rows == third);
        CHECK_FALSE(model.redo_rows(rows));
    }
    SECTION("the editor recording what it shows changes nothing") {
        model.record_rows(second);
        REQUIRE(model.redo_rows(rows));
        CHECK(rows == third);
    }
    SECTION("another notation of the same numbers is not an edit") {
        model.record_rows({{" 0", "100"}, {"10 ", "90"}, {"100", "50"}});
        REQUIRE(model.redo_rows(rows));
        CHECK(rows == third);
    }
    SECTION("an edit drops the undone ones") {
        const Rows other{{"0", "100"}, {"20", "90"}, {"100", "50"}};
        model.record_rows(other);
        CHECK_FALSE(model.redo_rows(rows));
        REQUIRE(model.undo_rows(rows));
        CHECK(rows == second);
        REQUIRE(model.redo_rows(rows));
        CHECK(rows == other);
    }
}

TEST_CASE("A curve model keeps its last steps", "[CurveModel]")
{
    OverhangSpeedModel model;
    const auto step = [](size_t i) { return Rows{{"0", "100"}, {"100", std::to_string(i)}}; };
    constexpr size_t dropped = 5;
    for (size_t i = 0; i <= CurveModel::maximum_steps + dropped; ++i)
        model.record_rows(step(i));
    Rows rows;
    size_t undone = 0;
    while (model.undo_rows(rows)) ++undone;
    CHECK(undone == CurveModel::maximum_steps);
    CHECK(rows == step(dropped));
}

TEST_CASE("Undoing a unit switch of an overhang speed model restores the unit", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,50.01%;100,12.34%", 20.);
    const Rows percent = model.rows();
    model.record_rows(percent);
    Rows speeds = percent;
    REQUIRE(model.convert_rows(speeds, OverhangSpeedUnit::MillimetersPerSecond));
    model.accept_rows(speeds);
    model.record_rows(speeds);

    Rows rows;
    REQUIRE(model.undo_rows(rows));
    CHECK(model.unit() == OverhangSpeedUnit::Percent);
    CHECK(rows == percent);
    model.accept_rows(rows);
    CHECK_FALSE(model.is_modified());

    REQUIRE(model.redo_rows(rows));
    CHECK(model.unit() == OverhangSpeedUnit::MillimetersPerSecond);
    CHECK(rows == speeds);
    // Switching back by hand still gives the speeds before the switch.
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    CHECK(rows == percent);
}

TEST_CASE("Undoing a unit switch does not mix up the speeds of the two units", "[OverhangSpeedModel]")
{
    // At 200mm/s 50% is 100mm/s, and 100% at the same overhang is 200mm/s, not the 50 the 100mm/s came from.
    OverhangSpeedModel model("10,50%;100,25%", 200.);
    Rows rows = model.rows();
    model.record_rows(rows);
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    REQUIRE(rows[1] == CurveModel::Row{"10", "100"});
    model.record_rows(rows);
    REQUIRE(model.undo_rows(rows));
    rows[1].second = "100";
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    CHECK(rows[1] == CurveModel::Row{"10", "200"});
}

TEST_CASE("A unit switch is undone also where the numbers stay the same", "[OverhangSpeedModel]")
{
    // At 100mm/s 50% is 50mm/s.
    OverhangSpeedModel model("100,50%", 100.);
    const Rows percent = model.rows();
    model.record_rows(percent);
    Rows rows = percent;
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    REQUIRE(rows == percent);
    model.record_rows(rows);
    REQUIRE(model.undo_rows(rows));
    CHECK(model.unit() == OverhangSpeedUnit::Percent);
    CHECK(rows == percent);
}

TEST_CASE("Points an undo brings back convert to the speeds they came from", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,50.01%;100,25%", 20.);
    const Rows percent = model.rows();
    Rows rows = percent;
    const auto switch_unit = [&model, &rows](OverhangSpeedUnit unit) {
        REQUIRE(model.convert_rows(rows, unit));
        model.record_rows(rows);
    };
    model.record_rows(rows);
    switch_unit(OverhangSpeedUnit::MillimetersPerSecond);
    const Rows speeds = rows;
    switch_unit(OverhangSpeedUnit::Percent);
    rows.erase(rows.begin() + 1);
    model.record_rows(rows);
    // The point at 10% is not among those of the last conversion to mm/s.
    switch_unit(OverhangSpeedUnit::MillimetersPerSecond);
    for (int i = 0; i < 3; ++i) REQUIRE(model.undo_rows(rows));
    REQUIRE(rows == speeds);
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    CHECK(rows == percent);
}

TEST_CASE("A curve model shown again after another one still redoes", "[CurveModel]")
{
    const Rows edited{{"0", "100"}, {"10,5", "90"}, {"100", "50"}}, last{{"0", "100"}, {"20", "90"}, {"100", "50"}};
    OverhangSpeedModel model("100,50%", 200.);
    model.record_rows(model.rows());
    model.record_rows(edited);
    model.record_rows(last);
    Rows rows;
    REQUIRE(model.undo_rows(rows));
    // The editor leaves the model with its rows accepted, and records the rows it loads on the way back.
    model.accept_rows(rows);
    REQUIRE(model.rows()[1] == CurveModel::Row{"10.5", "90"});
    model.record_rows(model.rows());
    REQUIRE(model.redo_rows(rows));
    CHECK(rows == last);
}

TEST_CASE("An edit after an undone unit switch stays in the restored unit", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("100,50%", 200.);
    const Rows percent = model.rows();
    Rows rows = percent;
    model.record_rows(rows);
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    model.record_rows(rows);
    REQUIRE(model.undo_rows(rows));
    rows[1].second = "60";
    const Rows edited = rows;
    model.record_rows(edited);
    CHECK_FALSE(model.redo_rows(rows));
    REQUIRE(model.undo_rows(rows));
    CHECK(rows == percent);
    REQUIRE(model.redo_rows(rows));
    CHECK(rows == edited);
    CHECK(model.unit() == OverhangSpeedUnit::Percent);
}

TEST_CASE("A failed unit switch keeps the speeds an earlier one converted", "[OverhangSpeedModel]")
{
    OverhangSpeedModel model("10,50.01%;100,25%", 20.);
    const Rows percent = model.rows();
    Rows rows = percent;
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::MillimetersPerSecond));
    Rows broken = rows;
    broken[2].second = "x";
    REQUIRE_FALSE(model.convert_rows(broken, OverhangSpeedUnit::Percent));
    CHECK(model.unit() == OverhangSpeedUnit::MillimetersPerSecond);
    REQUIRE(model.convert_rows(rows, OverhangSpeedUnit::Percent));
    CHECK(rows == percent);
}

TEST_CASE("Adding a point to an overhang speed model keeps it valid", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel model("100,50%", 200.);
    Rows rows = model.rows();
    int row = 1;
    REQUIRE(model.insert_point(rows, row));
    CHECK(row == 1);
    CHECK(rows.size() == 3);
    int error_row = -2;
    CHECK(validate(model, rows, error_row) == nullptr);
}

TEST_CASE("The overhang speed model view spans all overhangs and every speed", "[OverhangSpeedModel]")
{
    const OverhangSpeedModel model("10,150%;100,50%", 200.);
    const CurveViewLimits limits = model.view_limits();
    CHECK(limits.bounds.min_x == 0.);
    CHECK(limits.bounds.max_x == 100.);
    CHECK(limits.bounds.min_y == 0.);
    CHECK(limits.bounds.max_y == OverhangSpeedModel::maximum_speed(OverhangSpeedUnit::Percent));
    CHECK(limits.minimum_span <= 0.1);

    const CurveView view = model.fitted_view({0, 10, 100}, {100, 150, 50});
    CHECK(view.min_x == 0.);
    CHECK(view.max_x == 100.);
    CHECK(view.min_y == 0.);
    CHECK(view.max_y > 150.);
    CHECK(view.max_y <= limits.bounds.max_y);
}

TEST_CASE("The five overhang speed ranges give a curve through their targets", "[OverhangSpeedModel]")
{
    SECTION("targets in mm/s; 0 is the wall speed and the bridge speed ends it") {
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(0, 0, 50, 15, 10), 25., false, 200., 3.5) ==
              "10,200;25,200;50,50;75,15;87,10;100,25");
    }
    SECTION("targets in percent; the bridge speed converts through the wall speed") {
        const std::array<FloatOrPercent, 5> speeds{FloatOrPercent{0, false}, FloatOrPercent{80, true},
                                                   FloatOrPercent{60, true}, FloatOrPercent{40, true},
                                                   FloatOrPercent{20, true}};
        CHECK(overhang_speed_curve_from_ranges(speeds, 25., false, 200., 3.5) ==
              "10,100%;25,80%;50,60%;75,40%;87,20%;100,12.5%");
        SECTION("with the slowdown for curled perimeters the 87% target ends it") {
            CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 200., 3.5) ==
                  "10,100%;25,80%;50,60%;75,40%;87,20%;100,20%");
        }
    }
    SECTION("a 0-10% target starts slowing down where readings stop counting as inaccuracy") {
        const std::array<FloatOrPercent, 5> speeds{FloatOrPercent{90, true}, FloatOrPercent{80, true},
                                                   FloatOrPercent{60, true}, FloatOrPercent{40, true},
                                                   FloatOrPercent{20, true}};
        CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 200., 3.456) ==
              "3.46,100%;10,90%;25,80%;50,60%;75,40%;87,20%;100,20%");
        CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 200., 12.) ==
              "10,90%;25,80%;50,60%;75,40%;87,20%;100,20%");
        // An edge that rounds to 10% leaves the speed at the wall speed up to the 10% point anyway.
        CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 200., 9.996) ==
              "10,90%;25,80%;50,60%;75,40%;87,20%;100,20%");
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(50, 40, 30, 20, 10), 25., false, 200., 3.5) ==
              "3.5,200;10,50;25,40;50,30;75,20;87,10;100,25");
        SECTION("percent targets with the slowdown need no wall speed, a bridge speed to convert does") {
            CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 0., 3.5) ==
                  "3.5,100%;10,90%;25,80%;50,60%;75,40%;87,20%;100,20%");
            CHECK(overhang_speed_curve_from_ranges(speeds, 25., false, 0., 3.5).empty());
        }
    }
    SECTION("a target below 0.5mm/s is the wall speed, as slicing reads it") {
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(0.4, 0.3, 50, 0.45, 10), 25., false, 200., 3.5) ==
              "10,200;25,200;50,50;75,200;87,10;100,25");
        // 0.2% of 200mm/s is 0.4mm/s.
        const std::array<FloatOrPercent, 5> speeds{FloatOrPercent{0.2, true}, FloatOrPercent{80, true},
                                                   FloatOrPercent{0.2, true}, FloatOrPercent{40, true},
                                                   FloatOrPercent{20, true}};
        CHECK(overhang_speed_curve_from_ranges(speeds, 25., true, 200., 3.5) ==
              "10,100%;25,80%;50,100%;75,40%;87,20%;100,20%");
    }
    SECTION("speeds above the largest one a curve may have are that speed") {
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(0, 2500, 50, 15, 10), 25., false, 3000., 3.5) ==
              "10,2000;25,2000;50,50;75,15;87,10;100,25");
        CHECK(overhang_speed_curve_from_ranges({FloatOrPercent{0, false}, FloatOrPercent{1500, true},
                                                FloatOrPercent{60, true}, FloatOrPercent{40, true},
                                                FloatOrPercent{20, true}},
                                               25., true, 200., 3.5) ==
              "10,100%;25,1000%;50,60%;75,40%;87,20%;100,20%");
    }
    SECTION("a bridge speed above the wall speed ends at the wall speed") {
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(0, 0, 50, 15, 10), 300., false, 200., 3.5) ==
              "10,200;25,200;50,50;75,15;87,10;100,200");
    }
    SECTION("the unit of most set targets wins, a tie goes to percent") {
        CHECK(overhang_speed_curve_from_ranges({FloatOrPercent{0, false}, FloatOrPercent{100, false},
                                                FloatOrPercent{50, true}, FloatOrPercent{30, false},
                                                FloatOrPercent{10, true}},
                                               300., false, 200., 3.5) ==
              "10,100%;25,50%;50,50%;75,15%;87,10%;100,100%");
        CHECK(overhang_speed_curve_from_ranges({FloatOrPercent{0, false}, FloatOrPercent{100, false},
                                                FloatOrPercent{50, true}, FloatOrPercent{30, false},
                                                FloatOrPercent{20, false}},
                                               25., false, 200., 3.5) ==
              "10,200;25,100;50,100;75,30;87,20;100,25");
    }
    SECTION("a conversion with no known wall speed gives no curve") {
        CHECK(overhang_speed_curve_from_ranges(mm_per_s(0, 0, 50, 15, 10), 25., false, 0., 3.5).empty());
    }
    SECTION("every generated curve reads back") {
        const std::string value = overhang_speed_curve_from_ranges(mm_per_s(30, 0, 50, 300, 10), 25., false, 200., 3.5);
        INFO(value);
        CHECK(read_curve(value).x.size() == 7);
    }
}

TEST_CASE("The curve of the separate overhang speeds ends at the speed they give a fully overhanging wall",
          "[OverhangSpeedModel]")
{
    // The last point for a bridge speed of 25mm/s and an outer wall speed of 200mm/s.
    const auto end = [](const std::array<FloatOrPercent, 5>& speeds, bool curled, const FloatOrPercent& totally_speed,
                        std::optional<double> overhang_wall_speed, double bridge_speed = 25.) {
        const std::string value = overhang_speed_curve_from_ranges(speeds, bridge_speed, curled, 200., 3.5,
                                                                   totally_speed, overhang_wall_speed);
        return value.substr(value.rfind(';') + 1);
    };
    const FloatOrPercent none{0, false};

    SECTION("in mm/s") {
        const std::array<FloatOrPercent, 5> speeds = mm_per_s(0, 0, 50, 15, 10);
        CHECK(end(speeds, false, none, 300.) == "100,25");
        CHECK(end(speeds, false, {7, false}, 300.) == "100,7");
        // Above the bridge speed, and at most the outer wall speed.
        CHECK(end(speeds, false, {40, false}, 300.) == "100,40");
        CHECK(end(speeds, false, {250, false}, 300.) == "100,200");
        // A percentage is of the speed overhang walls refer to, which limits their 100% speed too.
        CHECK(end(speeds, false, {10, true}, 300.) == "100,30");
        CHECK(end(speeds, false, {40, false}, 30.) == "100,30");
        CHECK(end(speeds, false, none, 20.) == "100,25");
        SECTION("the slowdown for curled perimeters limits it to the 87% target") {
            CHECK(end(speeds, true, none, 300.) == "100,10");
            CHECK(end(speeds, true, none, 300., 5.) == "100,5");
            CHECK(end(speeds, true, {7, false}, 300.) == "100,7");
            CHECK(end(speeds, true, {40, false}, 300.) == "100,10");
            // A target of 0 is the wall speed.
            CHECK(end(mm_per_s(0, 0, 50, 15, 0), true, none, 300.) == "100,25");
            CHECK(end(mm_per_s(0, 0, 50, 15, 0), true, none, 20.) == "100,20");
        }
    }
    SECTION("in percent of the outer wall speed") {
        const std::array<FloatOrPercent, 5> speeds{FloatOrPercent{0, false}, FloatOrPercent{80, true},
                                                   FloatOrPercent{60, true}, FloatOrPercent{40, true},
                                                   FloatOrPercent{20, true}};
        CHECK(end(speeds, false, none, 300.) == "100,12.5%");
        CHECK(end(speeds, false, {5, false}, 300.) == "100,2.5%");
        CHECK(end(speeds, false, {16, true}, 300.) == "100,24%");
        CHECK(end(speeds, true, {16, true}, 300.) == "100,20%");
        CHECK(end(speeds, true, none, 300.) == "100,12.5%");
        // The 87% target of the slower overhang wall.
        CHECK(end(speeds, true, none, 60.) == "100,6%");
        CHECK(end(speeds, true, {16, true}, 60.) == "100,4.8%");
    }
    SECTION("its unit counts with those of the targets") {
        CHECK(end(mm_per_s(0, 0, 0, 0, 0), false, {7, false}, 300.) == "100,7");
        CHECK(end(mm_per_s(0, 0, 0, 0, 0), false, none, 300.) == "100,12.5%");
    }
    SECTION("without overhang walls it is the bridge speed") {
        CHECK(end(mm_per_s(0, 0, 50, 15, 10), false, {7, false}, std::nullopt) == "100,25");
        CHECK(end(mm_per_s(0, 0, 0, 0, 0), false, {7, false}, std::nullopt) == "100,12.5%");
    }
    SECTION("where the wall speed they refer to is not known") {
        CHECK(end(mm_per_s(0, 0, 50, 15, 10), false, {7, false}, 0.) == "100,7");
        CHECK(end(mm_per_s(0, 0, 50, 15, 10), false, {10, true}, 0.).empty());
        CHECK(end(mm_per_s(0, 0, 50, 15, 10), true, none, 0.) == "100,10");
    }
}

TEST_CASE("Overhangs a supported wall can read are its contour error in percent of the outer wall width",
          "[OverhangSpeedModel]")
{
    // A wall and the contours of the layer below are simplified separately: the wall by the resolution, an Arachne
    // wall within the maximum wall deviation if larger, and the contours by 0.0025mm. An outer wall width of 0 takes
    // the line width, and a line width of 0 is 1.125 times the nozzle.
    const auto [generator, deviation, outer_width, line_width, nozzle, error, width] =
        GENERATE(table<const char*, const char*, const char*, const char*, double, double, double>({
            {"classic", "0.02", "0.45", "0.42", 0.4, 0.012, 0.45},
            {"arachne", "0.02", "0.45", "0.42", 0.4, 0.02, 0.45},
            {"arachne", "0.005", "0.45", "0.42", 0.4, 0.012, 0.45},
            {"classic", "0.02", "110%", "0.42", 0.4, 0.012, 0.44},
            {"classic", "0.02", "0", "0.42", 0.4, 0.012, 0.42},
            {"classic", "0.02", "0", "105%", 0.4, 0.012, 0.42},
            {"classic", "0.02", "0", "0", 0.4, 0.012, 0.45},
            // No nozzle to size an automatic width: no limit.
            {"classic", "0.02", "0", "0", 0., 0.012, 0.},
        }));
    INFO(generator << ", deviation " << deviation << ", outer wall width " << outer_width << ", line width "
                   << line_width << ", nozzle " << nozzle);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"wall_generator", generator},
        {"resolution", "0.012"},
        {"wall_maximum_deviation", deviation},
        {"outer_wall_line_width", outer_width},
        {"line_width", line_width},
    });
    const double expected = width > 0. ? 100. * (error + 0.0025) / width : 0.;
    // Slicing sizes an automatic width in float.
    CHECK_THAT(overhang_speed_supported_limit(config, nozzle), WithinAbs(expected, 1e-6));
}

TEST_CASE("A nozzle variant's curve of the five overhang speed ranges takes its own settings", "[OverhangSpeedModel]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"wall_generator", "classic"},
        {"resolution", "0.012"},
        {"outer_wall_line_width", "0.45"},
        {"overhang_0_4_speed", "0,90%"},
        {"overhang_1_4_speed", "40,70%"},
        {"overhang_2_4_speed", "30,50%"},
        {"overhang_3_4_speed", "20,40%"},
        {"overhang_4_4_speed", "10,30%"},
        {"overhang_totally_speed", "0,10%"},
        {"bridge_speed", "25,35"},
        {"slowdown_for_curled_perimeters", "1,0"},
        {"outer_wall_speed", "100,120"},
        {"inner_wall_speed", "150,180"},
        {"detect_overhang_wall", "1"},
    });
    const double limit = overhang_speed_supported_limit(config, 0.4);
    // In mm/s, ended by the 87% target for the slowdown for curled perimeters.
    CHECK(overhang_speed_curve_from_config(config, 0, limit) == "10,100;25,40;50,30;75,20;87,10;100,10");
    // In %, from the supported limit of 3.22% to the 100% speed: 10% of the inner wall speed of 180mm/s that overhang
    // walls refer to, at an outer wall speed of 120mm/s.
    CHECK(overhang_speed_curve_from_config(config, 1, limit) ==
          "3.22,100%;10,90%;25,70%;50,50%;75,40%;87,30%;100,15%");
    // A column the settings do not have takes their first.
    CHECK(overhang_speed_curve_from_config(config, 2, limit) == overhang_speed_curve_from_config(config, 0, limit));
    // Overhang walls print as the outer and inner walls they are where they are not detected: at 100%, at the bridge
    // speed of 35mm/s at an outer wall speed of 120mm/s.
    config.set_deserialize_strict({{"detect_overhang_wall", "0"}});
    CHECK(overhang_speed_curve_from_config(config, 1, limit) ==
          "3.22,100%;10,90%;25,70%;50,50%;75,40%;87,30%;100,29.17%");
}

TEST_CASE("The default curve takes the parent's overhang speeds and the variant's own other settings",
          "[OverhangSpeedModel]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"wall_generator", "classic"},
        {"resolution", "0.012"},
        {"outer_wall_line_width", "0.45"},
        {"overhang_0_4_speed", "60,60"},
        {"overhang_1_4_speed", "55,55"},
        {"overhang_2_4_speed", "45,45"},
        {"overhang_3_4_speed", "35,35"},
        {"overhang_4_4_speed", "25,25"},
        {"overhang_totally_speed", "20,20"},
        {"bridge_speed", "25,35"},
        {"slowdown_for_curled_perimeters", "0,0"},
        {"outer_wall_speed", "120,90"},
    });
    DynamicPrintConfig parent = config;
    parent.set_deserialize_strict({
        {"overhang_0_4_speed", "0,90%"},
        {"overhang_1_4_speed", "0,70%"},
        {"overhang_2_4_speed", "50,50%"},
        {"overhang_3_4_speed", "30,40%"},
        {"overhang_4_4_speed", "10,30%"},
        {"overhang_totally_speed", "0,0"},
        {"bridge_speed", "50,50"},
        {"slowdown_for_curled_perimeters", "1,1"},
        {"outer_wall_speed", "200,200"},
    });
    const double limit = overhang_speed_supported_limit(config, 0.4);
    // The ranges at the wall speed take the variant's 120mm/s, and the curve ends at its bridge speed of 25mm/s.
    CHECK(overhang_speed_default_curve(config, parent, 0, limit) == "10,120;25,120;50,50;75,30;87,10;100,25");
    // In %, ending at the variant's bridge speed of 35mm/s at its wall speed of 90mm/s.
    CHECK(overhang_speed_default_curve(config, parent, 1, limit) ==
          "3.22,100%;10,90%;25,70%;50,50%;75,40%;87,30%;100,38.89%");
    // A parent with one column gives every variant its speeds: the variant's own wall speed is 90mm/s.
    parent.set_deserialize_strict({
        {"overhang_0_4_speed", "0"},
        {"overhang_1_4_speed", "0"},
        {"overhang_2_4_speed", "50"},
        {"overhang_3_4_speed", "30"},
        {"overhang_4_4_speed", "10"},
        {"overhang_totally_speed", "5"},
    });
    CHECK(overhang_speed_default_curve(config, parent, 1, limit) == "10,90;25,90;50,50;75,30;87,10;100,5");
}

TEST_CASE("The overhang speed model settings are expert speed settings of each nozzle variant",
          "[OverhangSpeedModel][Config]")
{
    const std::string key = GENERATE(as<std::string>{}, "enable_overhang_speed_model", "overhang_speed_model");
    CAPTURE(key);
    const ConfigOptionDef* def = print_config_def.get(key);
    REQUIRE(def != nullptr);
    CHECK(def->mode == comExpert);
    CHECK(def->category == "Speed");
    // Stored per nozzle variant, as the overhang speeds the model replaces.
    CHECK(print_options_with_variant.count(key) == 1);
    // A wall setting, which an object, a part or a height range can override.
    CHECK(PrintRegionConfig::defaults().has(key));
}

TEST_CASE("The overhang speed model is off and empty by default", "[OverhangSpeedModel][Config]")
{
    const PrintRegionConfig& defaults = PrintRegionConfig::defaults();
    CHECK(defaults.enable_overhang_speed_model.values == std::vector<unsigned char>{0});
    // Nullable, as the switches of the overhang speeds of a nozzle variant.
    const ConfigOptionDef* enable = print_config_def.get("enable_overhang_speed_model");
    REQUIRE(enable != nullptr);
    CHECK(enable->nullable);
    // An empty model leaves the five overhang speed ranges in place.
    CHECK(defaults.overhang_speed_model.values == std::vector<std::string>{""});
}

// The points of a model are separated by ';', which also separates the values of the nozzle variants.
TEST_CASE("The overhang speed models of the nozzle variants are saved and read back whole",
          "[OverhangSpeedModel][Config]")
{
    const std::vector<std::string> models = {"", "10,90%;100,50%", "5,180;100,40"};
    DynamicPrintConfig saved;
    saved.set_key_value("overhang_speed_model", new ConfigOptionStrings(models));
    DynamicPrintConfig read;
    read.set_deserialize_strict("overhang_speed_model", saved.opt_serialize("overhang_speed_model"));
    CHECK(read.option<ConfigOptionStrings>("overhang_speed_model")->values == models);
}
