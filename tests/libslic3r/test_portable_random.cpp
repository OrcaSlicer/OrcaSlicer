// The portable draws must give the same numbers on every platform. The pinned values below were made on Linux;
// a platform that gives others no longer slices like the rest. Where a test is built against MSVC's library,
// it also checks that the draws equal what that library gives, so Windows output does not change. A double between
// two bounds is checked by its pinned value only: MSVC computes it in one expression, which arm64 compilers fuse.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/PortableRandom.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <numeric>
#include <random>
#include <vector>

using namespace Slic3r;

namespace {

uint64_t bits_of(double value)
{
    uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

} // namespace

TEST_CASE("A random index is the same on every platform", "[PortableRandom]")
{
    std::mt19937_64 engine;
    std::vector<uint64_t> indices;
    for (uint64_t n = 1; n <= 6; ++n)
        indices.push_back(portable::random_below(engine, n));
    CHECK(indices == std::vector<uint64_t>{ 0, 0, 2, 3, 0, 2 });
}

TEST_CASE("A random index takes a draw from the engine even when there is one choice", "[PortableRandom]")
{
    std::mt19937_64 engine;
    std::mt19937_64 reference;
    reference.discard(1);
    CHECK(portable::random_below(engine, 1) == 0);
    CHECK(engine() == reference());
}

TEST_CASE("A random index from a wide range is the same on every platform", "[PortableRandom]")
{
    // Most draws fall below the rejection threshold for this range, so the redraw path runs.
    std::mt19937_64       engine;
    const uint64_t        n = (uint64_t(1) << 63) + 1;
    std::vector<uint64_t> indices;
    for (int i = 0; i < 3; ++i)
        indices.push_back(portable::random_below(engine, n));
    CHECK(indices == std::vector<uint64_t>{ 7257142393139058515u, 6554785140758948860u, 8731469323574217161u });
}

TEST_CASE("A random integer between two bounds given in reverse order stays between them", "[PortableRandom]")
{
    std::mt19937 engine;
    for (int i = 0; i < 100; ++i) {
        const int value = portable::random_between(engine, 5, 1);
        CHECK(value >= 1);
        CHECK(value <= 5);
    }
}

TEST_CASE("A shuffle is the same on every platform", "[PortableRandom]")
{
    std::mt19937     engine(3);
    std::vector<int> values(8);
    std::iota(values.begin(), values.end(), 0);
    portable::shuffle(values.begin(), values.end(), engine);
    CHECK(values == std::vector<int>{ 6, 5, 3, 0, 7, 1, 2, 4 });
}

TEST_CASE("A random number in [0, 1) is the same on every platform", "[PortableRandom]")
{
    std::mt19937_64 engine64{ 27644437 };
    std::mt19937    engine32{ 27644437 };
    CHECK(bits_of(portable::random_unit(engine64)) == 0x3fedf5fc73c476c2u); // 0.93627760516002234
    CHECK(bits_of(portable::random_unit(engine32)) == 0x3fd4d531125adb28u); // 0.32551218788596481
}

TEST_CASE("A random double between two bounds is the same on every platform", "[PortableRandom]")
{
    std::mt19937 engine{ 27644437 };
    CHECK(bits_of(portable::random_between(engine, -3.5, 12.25)) == 0x3ffa07713845beecu); // 1.6268169592039454
}

TEST_CASE("A sample keeps the same elements on every platform", "[PortableRandom]")
{
    std::mt19937     engine;
    std::vector<int> population(10), picked;
    std::iota(population.begin(), population.end(), 0);
    portable::sample(population.begin(), population.end(), std::back_inserter(picked), 3, engine);
    CHECK(picked == std::vector<int>{ 1, 4, 7 });
}

TEST_CASE("A random index equals the standard library's where it uses the same algorithm", "[PortableRandom]")
{
#if defined(__GLIBCXX__) || defined(_MSVC_STL_VERSION)
    // The whole int range is left out: libstdc++ takes the high half of a 64-bit draw there, MSVC the low half.
    const int low  = GENERATE(0, -5, -1000000);
    const int high = GENERATE(0, 1, 6, 999, 2147483647);
    CAPTURE(low, high);
    std::mt19937_64 engine64, reference64;
    std::mt19937    engine32(7), reference32(7);
    for (int i = 0; i < 200; ++i) {
        CHECK(portable::random_between(engine64, low, high) == std::uniform_int_distribution<int>(low, high)(reference64));
        CHECK(portable::random_between(engine32, low, high) == std::uniform_int_distribution<int>(low, high)(reference32));
    }
#else
    SKIP("This standard library computes uniform_int_distribution differently");
#endif
}

TEST_CASE("A shuffle, a sample and a random number equal MSVC's library", "[PortableRandom]")
{
#if defined(_MSVC_STL_VERSION)
    const size_t size = GENERATE(0, 1, 2, 9, 1000);
    CAPTURE(size);
    std::vector<int> values(size), reference(size);
    std::iota(values.begin(), values.end(), 0);
    std::iota(reference.begin(), reference.end(), 0);
    std::mt19937    engine32(11), reference32(11);
    std::mt19937_64 engine64(11), reference64(11);
    portable::shuffle(values.begin(), values.end(), engine32);
    std::shuffle(reference.begin(), reference.end(), reference32);
    CHECK(values == reference);
    portable::shuffle(values.begin(), values.end(), engine64);
    std::shuffle(reference.begin(), reference.end(), reference64);
    CHECK(values == reference);
    std::vector<int> picked, reference_picked;
    portable::sample(values.begin(), values.end(), std::back_inserter(picked), 3, engine32);
    std::sample(reference.begin(), reference.end(), std::back_inserter(reference_picked), 3, reference32);
    CHECK(picked == reference_picked);
    for (int i = 0; i < 200; ++i) {
        CHECK(portable::random_between(engine64, -2147483647 - 1, 2147483647) == std::uniform_int_distribution<int>(-2147483647 - 1, 2147483647)(reference64));
        CHECK(portable::random_between(engine32, -2147483647 - 1, 2147483647) == std::uniform_int_distribution<int>(-2147483647 - 1, 2147483647)(reference32));
        CHECK(bits_of(portable::random_unit(engine64)) == bits_of(std::uniform_real_distribution<double>()(reference64)));
        CHECK(bits_of(portable::random_unit(engine32)) == bits_of(std::uniform_real_distribution<double>()(reference32)));
    }
#else
    SKIP("Only MSVC's library is the reference for shuffles, samples and real numbers");
#endif
}
