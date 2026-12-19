#include <catch2/catch_test_macros.hpp>
#include <string>

#include "slic3r/Utils/ElegooDiscovery.hpp"

using namespace Slic3r;

TEST_CASE("An Elegoo printer answer to the discovery message is read into a printer", "[ElegooDiscovery]")
{
    const std::string answer = R"({"Id":"979d4C788A4a78bC777A870F1A02867A","Data":{"Name":"Centauri Carbon","MachineName":"Centauri Carbon",)"
                               R"("BrandName":"ELEGOO","MainboardIP":"192.168.1.158","ProtocolVersion":"V3.0.0","FirmwareVersion":"V1.4.49"}})";
    ElegooDiscoveredPrinter printer;
    REQUIRE(ElegooDiscovery::parse_response(answer, "192.168.1.158", printer));
    CHECK(printer.ip == "192.168.1.158");
    CHECK(printer.name == "Centauri Carbon");
    CHECK(printer.model == "Centauri Carbon");
    CHECK(printer.firmware == "1.4.49");
}

TEST_CASE("A datagram that is not from an Elegoo printer is not a printer", "[ElegooDiscovery]")
{
    ElegooDiscoveredPrinter printer;
    CHECK_FALSE(ElegooDiscovery::parse_response("", "192.168.1.2", printer));
    CHECK_FALSE(ElegooDiscovery::parse_response("not json", "192.168.1.2", printer));
    CHECK_FALSE(ElegooDiscovery::parse_response(R"({"Data":{"Name":"x"}})", "192.168.1.2", printer));
    CHECK_FALSE(ElegooDiscovery::parse_response(R"({"Id":"x","Data":"text"})", "192.168.1.2", printer));
}
