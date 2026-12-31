#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "catch2/catch_test_macros.hpp"
#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <limits>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

void check_diameters(const std::vector<double> &actual, const std::vector<double> &expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t index = 0; index < expected.size(); ++index) {
        INFO("logical extruder " << index);
        CHECK_THAT(actual[index], WithinAbs(expected[index], 1e-9));
    }
}

// A report that cannot be applied completely must come back empty, so a caller that writes what it
// gets never leaves the preset with a mix of new and stale diameters.
void check_invalid(const std::vector<int> &physical_extruder_map, const std::vector<double> &device_diameters,
                   const std::vector<int> &expected_invalid_tools)
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;
    CHECK_FALSE(map_device_nozzle_diameters(physical_extruder_map, device_diameters, diameters, invalid_tools));
    CHECK(diameters.empty());
    CHECK(invalid_tools == expected_invalid_tools);
}

} // namespace

TEST_CASE("A single tool maps its reported diameter to the preset's only extruder", "[NozzleDiameterSync]")
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;

    REQUIRE(map_device_nozzle_diameters({0}, {0.4}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.4});
}

TEST_CASE("Equal dual-tool diameters map in preset order", "[NozzleDiameterSync]")
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;

    REQUIRE(map_device_nozzle_diameters({0, 1}, {0.6, 0.6}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.6, 0.6});
}

TEST_CASE("Mixed dual-tool diameters follow the physical extruder map", "[NozzleDiameterSync]")
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;

    // Logical 0 drives device tool 0 and logical 1 drives device tool 1.
    REQUIRE(map_device_nozzle_diameters({0, 1}, {0.4, 0.6}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.4, 0.6});

    // The same device report with the physical map inverted puts 0.6 on logical 0. Bambu's legacy
    // two-tool fallback uses this inversion when the profile has no two-entry map.
    diameters.clear();
    invalid_tools.clear();
    REQUIRE(map_device_nozzle_diameters({1, 0}, {0.4, 0.6}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.6, 0.4});
}

TEST_CASE("A printer with more than two tools maps every diameter to its logical extruder", "[NozzleDiameterSync]")
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;

    // Device tools 0, 1 and 2 report 0.6, 0.8 and 0.4; logical extruders 0, 1 and 2 drive 2, 0 and 1.
    REQUIRE(map_device_nozzle_diameters({2, 0, 1}, {0.6, 0.8, 0.4}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.4, 0.6, 0.8});
}

TEST_CASE("Two logical extruders can drive one toolhead", "[NozzleDiameterSync]")
{
    std::vector<double> diameters;
    std::vector<int>    invalid_tools;

    // A non-permutation map still has a defined diameter for each logical extruder.
    REQUIRE(map_device_nozzle_diameters({0, 0}, {0.5, 0.8}, diameters, invalid_tools));
    CHECK(invalid_tools.empty());
    check_diameters(diameters, {0.5, 0.5});
}

TEST_CASE("A missing device diameter invalidates the whole set and names the extruder", "[NozzleDiameterSync]")
{
    check_invalid({0, 1}, {0.4}, {1});
}

TEST_CASE("An unusable reported diameter invalidates the whole set and names the extruder", "[NozzleDiameterSync]")
{
    const double unusable = GENERATE(-0.4, 0.0, std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::infinity());
    INFO("unusable diameter " << unusable);
    check_invalid({0, 1}, {0.4, unusable}, {1});
}

TEST_CASE("An invalid physical extruder map invalidates the logical extruder", "[NozzleDiameterSync]")
{
    check_invalid({0, 2}, {0.4, 0.6}, {1});
    check_invalid({0, -1}, {0.4, 0.6}, {1});
}

TEST_CASE("Every unusable tool is named when several lack a diameter", "[NozzleDiameterSync]")
{
    check_invalid({0, 1, 2}, {0.4, 0.0}, {1, 2});
}
