#include <catch2/catch_test_macros.hpp>

#include "slic3r/Utils/PorcaRelease.hpp"

#include <optional>
#include <string>

using namespace Slic3r;

TEST_CASE("Porca release tags carry the application version", "[PorcaRelease]")
{
    CHECK(porca_release_version("porca-v1.0.0-beta.1") == std::optional<std::string>("1.0.0-beta.1"));
    CHECK(porca_release_version("porca-v1.2.3") == std::optional<std::string>("1.2.3"));
}

TEST_CASE("Other tags in the release feed are not Porca versions", "[PorcaRelease]")
{
    // Date-stamped developer previews would otherwise compare as version 2026.
    CHECK_FALSE(porca_release_version("porca-preview-2026.10.26"));
    CHECK_FALSE(porca_release_version("v2.5.0"));
    CHECK_FALSE(porca_release_version("porca-v"));
    CHECK_FALSE(porca_release_version("porca-vnext"));
    CHECK_FALSE(porca_release_version(""));
}
