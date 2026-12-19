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
    REQUIRE(check_filament_material_tag("PLA", "PLA") == TagCheckAffirmative);
    REQUIRE(check_filament_material_tag("PETG", "PETG") == TagCheckAffirmative);
}

TEST_CASE("Known filament material tag returns negative when the edited preset uses another material", "[HintNotification]")
{
    REQUIRE(check_filament_material_tag("PLA", "PETG") == TagCheckNegative);
    REQUIRE(check_filament_material_tag("ABS", "") == TagCheckNegative);
}

TEST_CASE("Unknown or partial filament material tag returns not compatible", "[HintNotification]")
{
    REQUIRE(check_filament_material_tag("UNKNOWN_MATERIAL", "PLA") == TagCheckNotCompatible);
    REQUIRE(check_filament_material_tag("UNKNOWN_MATERIAL", "UNKNOWN_MATERIAL") == TagCheckNotCompatible);
    REQUIRE(check_filament_material_tag("PL", "PLA") == TagCheckNotCompatible);
    REQUIRE(check_filament_material_tag("", "PLA") == TagCheckNotCompatible);
}
