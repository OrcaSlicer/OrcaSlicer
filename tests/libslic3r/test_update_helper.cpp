#include <catch2/catch_all.hpp>

#include "catch2/catch_test_macros.hpp"
#include "slic3r/UpdateHelper/InstallDecision.hpp"

using namespace Slic3r;

// A per-user tree, which is what a fresh install is, is writable by the account
// that runs the application.
TEST_CASE("An install into a writable tree runs without the administrator prompt", "[UpdateHelper]")
{
    CHECK_FALSE(Slic3r::Updater::install_needs_elevation(true));
}

TEST_CASE("An install into a tree this user cannot write goes through the prompt", "[UpdateHelper]")
{
    CHECK(Slic3r::Updater::install_needs_elevation(false));
}
