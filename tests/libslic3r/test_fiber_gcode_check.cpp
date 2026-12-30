#include <catch2/catch_test_macros.hpp>

#include "libslic3r/GCode/FiberGCodeCheck.hpp"
#include "libslic3r/libslic3r.h"

#include <boost/nowide/fstream.hpp>

#include <cmath>
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

using Rules = std::set<int>;

Rules broken(const std::string &gcode)
{
    Rules rules;
    for (const FiberViolation &violation : check_fiber_gcode(gcode))
        rules.insert(violation.rule);
    return rules;
}

// The file scripts/tests/test_fibre_check.py uses. The cases below are the ones in that test.
std::string reference(bool smooth = false)
{
    boost::nowide::ifstream file(std::string(TEST_DATA_DIR) + (smooth ? "/fibreseek_smooth_strands.gcode" : "/fibreseek_strands.gcode"));
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string changed(const std::string &from, const std::string &to, bool smooth = false)
{
    std::string  gcode = reference(smooth);
    const size_t pos   = gcode.find(from);
    REQUIRE(pos != std::string::npos);
    return gcode.replace(pos, from.size(), to);
}

std::vector<std::pair<double, double>> polygon_of_radius(double radius, int corners)
{
    std::vector<std::pair<double, double>> points;
    for (int i = 0; i < corners; ++i)
        points.emplace_back(radius * std::cos(2. * PI * i / corners), radius * std::sin(2. * PI * i / corners));
    return points;
}

} // namespace

TEST_CASE("Emitted fiber strands pass every check", "[FiberGCodeCheck]")
{
    REQUIRE(!reference().empty());
    CHECK(broken(reference()) == Rules{});
}

TEST_CASE("Each fault in fiber G-code breaks its rule", "[FiberGCodeCheck]")
{
    CHECK(broken(changed("G0 Z1 F600\nG1 X25", "G0 Z0 F600\nG1 X25")) == Rules{1});
    CHECK(broken(changed("U55 ;", "U50 ;")) == Rules{2});
    CHECK(broken(changed("G0 Z2 F600", "G0 Z1.5 F600")) == Rules{2});
    CHECK(broken(changed("M2800\n", "M2800\nM2800\n")) == Rules{3});
    CHECK(broken(changed("G1 X0 Y19.4 V0.16625", "G1 X0 Y19.4 V0.16625 U5 P0.03325")) == Rules{3});
    CHECK(broken(changed("M2800\n", "")).count(3) == 1);
    CHECK(broken(changed("G1 X6.8 Y0 V0.16625\nG1 X31.2 Y0 V0.83125 F900\n", "")) == Rules{4});
    CHECK(broken(changed("M2800\n", "G1 U-1 F600\nM2800\n")) == Rules{5});
    CHECK(broken(changed("G0 X60 Y1.2 F180", "G0 X60 Y1.12 F180")) == Rules{6});
    CHECK(broken(changed("G0 X60 Y1.2 F180\n", "")).count(6) == 1);
    CHECK(broken(changed("G0 X60 Y1.2 F180", "G0 X60 Y1.2 F1800")) == Rules{7});
    CHECK(broken(changed("M1001 L200", "M1001 L190")) == Rules{10});
    CHECK(broken(changed("V0.2375 U5", "V0.3 U5")) == Rules{11});
    CHECK(broken(changed("G0 Z6 F600\nT1", "T1")) == Rules{12});
    CHECK(broken(changed("T0\n", "T1\n")) == Rules{12});
    CHECK(broken(changed("T0\n", "T0\nSET_EXTRUDER_MODE MODE=1\n")) == Rules{12});
    CHECK(broken(changed("G0 X60 Y1.2 F180\n", "G0 X60 Y1.2 F180\nG1 X60 Y1.2 V0.02375 U0.5 P0.0475\n")) == Rules{13});
}

TEST_CASE("Each fault on smooth curves breaks its rule", "[FiberGCodeCheck]")
{
    REQUIRE(!reference(true).empty());
    CHECK(broken(reference(true)) == Rules{});
    CHECK(broken(changed("V0.03031 U0.63806", "V0.03325 U0.7", true)) == Rules{6});
    CHECK(broken(changed("G1 X56.537 Y12.348 V0.03031 U0.63806 P0.0475", "G0 X56.537 Y12.348", true)) == Rules{6, 10});
    CHECK(broken(changed("M1001 L111\n", "M1001 L111\n; Smooth fiber curves\n")) == Rules{6});
    CHECK(broken(changed("G0 X60 Y1.2 F180\n", "", true)).count(6) == 1);
    CHECK(broken(changed("G0 X60 Y1.2 F180", "G0 X60 Y1.2 F1800", true)) == Rules{7});
    CHECK(broken(changed("G1 X8.8 Y30 V1.16375 F900\n", "", true)) == Rules{4});
    CHECK(broken(changed("M1001 L111", "M1001 L105", true)) == Rules{10});
}

TEST_CASE("A fault in fiber G-code is reported with its line", "[FiberGCodeCheck]")
{
    const std::vector<FiberViolation> violations = check_fiber_gcode(changed("M1001 L200", "M1001 L190"));
    REQUIRE(violations.size() == 1);
    CHECK(violations.front().line == 6);
}

TEST_CASE("Bends of a fiber path are limited", "[FiberGCodeCheck]")
{
    CHECK_FALSE(fiber_path_bends_too_tightly(polygon_of_radius(4., 24), true));
    CHECK(fiber_path_bends_too_tightly(polygon_of_radius(1.5, 24), true));
    // Right angles between long lines, but not next to each other.
    CHECK_FALSE(fiber_path_bends_too_tightly({{0, 0}, {30, 0}, {30, 30}, {0, 30}}, true));
    CHECK(fiber_path_bends_too_tightly({{0, 0}, {30, 0}, {30, 3}, {0, 3}}, true));
    CHECK(fiber_path_bends_too_tightly({{0, 0}, {30, 0}, {30, 1}, {-40, 1}}, false));
    CHECK(fiber_path_bends_too_tightly({{0, 0}, {30, 0}, {-30, 40}}, false));
}
