#include <catch2/catch_test_macros.hpp>

#include "slic3r/Utils/PrusaLinkFilament.hpp"

using namespace Slic3r;

TEST_CASE("PrusaLink reports the active tool's material from printer telemetry", "[PrusaLinkFilament]")
{
    const auto result = parse_prusalink_filament(R"({"telemetry":{"temp-nozzle":20,"material":" PETG "},"state":{"text":"Operational"}})", 200);
    CHECK(result.state == PrusaLinkFilament::State::loaded);
    CHECK(result.material == "PETG");
    const auto custom = parse_prusalink_filament(R"({"telemetry":{"material":"CUSTOM"}})", 200);
    CHECK(custom.state == PrusaLinkFilament::State::loaded);
    CHECK(custom.material == "CUSTOM");
}

TEST_CASE("PrusaLink distinguishes an unloaded nozzle from a missing material report", "[PrusaLinkFilament]")
{
    using State = PrusaLinkFilament::State;
    CHECK(parse_prusalink_filament(R"({"telemetry":{"material":"---"}})", 200).state == State::unloaded);
    CHECK(parse_prusalink_filament(R"({"telemetry":{"material":""}})", 200).state == State::unloaded);
    CHECK(parse_prusalink_filament(R"({"telemetry":{}})", 200).state == State::not_reported);
    CHECK(parse_prusalink_filament(R"({"telemetry":{"material":7}})", 200).state == State::not_reported);
    CHECK(parse_prusalink_filament(R"({"telemetry":{"material":"PL\nA"}})", 200).state == State::not_reported);
    CHECK(parse_prusalink_filament("invalid JSON", 200).state == State::not_reported);
}

TEST_CASE("PrusaLink only accepts material from a successful printer reply", "[PrusaLinkFilament]")
{
    using State = PrusaLinkFilament::State;
    constexpr auto body = R"({"telemetry":{"material":"PLA"}})";
    CHECK(parse_prusalink_filament(body, 401).state == State::credentials_rejected);
    CHECK(parse_prusalink_filament(body, 403).state == State::credentials_rejected);
    CHECK(parse_prusalink_filament(body, 404).state == State::not_reported);
    CHECK(parse_prusalink_filament(body, 302).state == State::failed);
    CHECK(parse_prusalink_filament({}, 0).state == State::failed);
}

TEST_CASE("PrusaLink suggests presets of the reported material type", "[PrusaLinkFilament]")
{
    CHECK(prusalink_material_matches("PETG", "petg"));
    CHECK(prusalink_material_matches("FLEX", "TPU"));
    CHECK(prusalink_material_matches("FLEX", "FLEX"));
    CHECK_FALSE(prusalink_material_matches("PETG", "PETG-CF"));
    CHECK_FALSE(prusalink_material_matches("CUSTOM", "PLA"));
    CHECK_FALSE(prusalink_material_matches("", ""));
}
