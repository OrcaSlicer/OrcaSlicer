// Windows include prologue: HintNotification.hpp pulls in <wx/event.h>, which includes <windows.h>.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/HintNotification.hpp"

using namespace Slic3r::GUI;

TEST_CASE("Known filament material tag matches the edited preset filament type", "[HintNotification]")
{
    REQUIRE(check_filament_material_tag("PLA", "PLA") == HintTagCheckResult::Affirmative);
    REQUIRE(check_filament_material_tag("PETG", "PETG") == HintTagCheckResult::Affirmative);
}

TEST_CASE("Known filament material tag returns negative when the edited preset uses another material", "[HintNotification]")
{
    REQUIRE(check_filament_material_tag("PLA", "PETG") == HintTagCheckResult::Negative);
    REQUIRE(check_filament_material_tag("ABS", "") == HintTagCheckResult::Negative);
}

TEST_CASE("Unknown or partial filament material tag returns not compatible", "[HintNotification]")
{
    REQUIRE(check_filament_material_tag("UNKNOWN_MATERIAL", "PLA") == HintTagCheckResult::NotCompatible);
    REQUIRE(check_filament_material_tag("UNKNOWN_MATERIAL", "UNKNOWN_MATERIAL") == HintTagCheckResult::NotCompatible);
    REQUIRE(check_filament_material_tag("PL", "PLA") == HintTagCheckResult::NotCompatible);
    REQUIRE(check_filament_material_tag("", "PLA") == HintTagCheckResult::NotCompatible);
}
