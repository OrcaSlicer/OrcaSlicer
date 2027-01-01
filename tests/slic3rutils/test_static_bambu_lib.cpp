#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <utility>

#include "slic3r/GUI/Printer/StaticBambuLib.hpp"

TEST_CASE("StaticBambuLib publishes a failing fake table when the source module is unavailable", "[StaticBambuLib]")
{
    REQUIRE_FALSE(StaticBambuLib::initialize());
    CHECK_FALSE(StaticBambuLib::is_ready());

    StaticBambuLib::Lease lease = StaticBambuLib::get();
    REQUIRE(static_cast<bool>(lease));
    CHECK(lease->Bambu_Create == &StaticBambuLib::Fake_Bambu_Create);
    CHECK(lease->Bambu_Create(nullptr, "") == -2);
    CHECK(lease->Bambu_Open == nullptr);

    lease.reset();
    CHECK_FALSE(static_cast<bool>(lease));
}

TEST_CASE("A StaticBambuLib lease can be moved and releases its table access on reset", "[StaticBambuLib]")
{
    REQUIRE_FALSE(StaticBambuLib::initialize());

    StaticBambuLib::Lease first = StaticBambuLib::get();
    REQUIRE(static_cast<bool>(first));

    StaticBambuLib::Lease moved = std::move(first);
    CHECK_FALSE(static_cast<bool>(first));
    REQUIRE(static_cast<bool>(moved));
    CHECK(moved->Bambu_Create == &StaticBambuLib::Fake_Bambu_Create);

    StaticBambuLib::Lease assigned;
    assigned = std::move(moved);
    CHECK_FALSE(static_cast<bool>(moved));
    REQUIRE(static_cast<bool>(assigned));
    assigned.reset();
    CHECK_FALSE(static_cast<bool>(assigned));
}

TEST_CASE("An abortable StaticBambuLib drain times out while a lease is active and keeps accepting leases",
          "[StaticBambuLib]")
{
    REQUIRE_FALSE(StaticBambuLib::initialize());

    StaticBambuLib::Lease active = StaticBambuLib::get();
    REQUIRE(static_cast<bool>(active));

    CHECK_FALSE(StaticBambuLib::release_until(std::chrono::steady_clock::now()));

    StaticBambuLib::Lease replacement = StaticBambuLib::get();
    CHECK(static_cast<bool>(replacement));
    replacement.reset();
    active.reset();
}

TEST_CASE("A StaticBambuLib drain clears the table after leases release and initialize republishes it",
          "[StaticBambuLib]")
{
    REQUIRE_FALSE(StaticBambuLib::initialize());

    StaticBambuLib::Lease active = StaticBambuLib::get();
    REQUIRE(static_cast<bool>(active));
    active.reset();

    REQUIRE(StaticBambuLib::release_until(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    CHECK_FALSE(StaticBambuLib::is_ready());
    CHECK_FALSE(static_cast<bool>(StaticBambuLib::get()));

    REQUIRE_FALSE(StaticBambuLib::initialize());
    CHECK_FALSE(StaticBambuLib::is_ready());
    StaticBambuLib::Lease reopened = StaticBambuLib::get();
    CHECK(static_cast<bool>(reopened));
    reopened.reset();
}
