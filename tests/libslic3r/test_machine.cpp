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

TEST_CASE("A machine's traits follow its family for now", "[Machine]")
{
    const Machine bambu   = Machine::from_bambu_flag(true);
    const Machine generic = Machine::from_bambu_flag(false);
    CHECK(bambu.groups_filaments_onto_nozzles());
    CHECK_FALSE(generic.groups_filaments_onto_nozzles());
}
