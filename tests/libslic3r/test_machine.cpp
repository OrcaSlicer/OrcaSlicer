#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Machine.hpp"

using namespace Slic3r;

TEST_CASE("A machine built from the Bambu flag reports that family", "[Machine]")
{
    CHECK(Machine::from_bambu_flag(true).is_bambu());
    CHECK(Machine::from_bambu_flag(true).family == MachineFamily::Bambu);
    CHECK_FALSE(Machine::from_bambu_flag(false).is_bambu());
    CHECK(Machine::from_bambu_flag(false).family == MachineFamily::Generic);
    CHECK(Machine{}.family == MachineFamily::Generic);
    CHECK(Machine::from_bambu_flag(true) == Machine::from_bambu_flag(true));
    CHECK(Machine::from_bambu_flag(true) != Machine{});
}

TEST_CASE("Only a Bambu machine groups filaments onto its nozzles", "[Machine]")
{
    CHECK(Machine::from_bambu_flag(true).groups_filaments_onto_nozzles());
    CHECK_FALSE(Machine::from_bambu_flag(false).groups_filaments_onto_nozzles());
    CHECK_FALSE(Machine{}.groups_filaments_onto_nozzles());
}
