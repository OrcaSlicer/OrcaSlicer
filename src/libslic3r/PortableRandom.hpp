#pragma once

#include <cassert>
#include <cstdint>
#include <iterator>
#include <utility>

namespace Slic3r {

// Random draws that come out the same on every platform.
//
// The standard fixes what std::mt19937 and std::mt19937_64 return for a seed, but not how a distribution or
// std::shuffle turns those numbers into a result: libstdc++, libc++ and MSVC's library each use their own
// algorithm. A seeded draw in the slicing path therefore gave different G-code on Linux, macOS and Windows.
// These functions follow the algorithms of MSVC's library, so Windows keeps its results. random_below also gives
// libstdc++'s results, but the shuffle, sample and real-number draws do not.
namespace portable {

namespace detail {

// The high 64 bits of a * b; the low 64 bits go to `low`.
inline uint64_t multiply_high(uint64_t a, uint64_t b, uint64_t &low)
{
    const uint64_t a_lo = a & 0xffffffffu, a_hi = a >> 32;
    const uint64_t b_lo = b & 0xffffffffu, b_hi = b >> 32;
    const uint64_t lo_lo = a_lo * b_lo, hi_lo = a_hi * b_lo, lo_hi = a_lo * b_hi, hi_hi = a_hi * b_hi;
    const uint64_t middle = (lo_lo >> 32) + (hi_lo & 0xffffffffu) + lo_hi;
    low = (middle << 32) | (lo_lo & 0xffffffffu);
    return hi_hi + (hi_lo >> 32) + (middle >> 32);
}

template<class Engine> constexpr bool has_32_bits = Engine::min() == 0 && Engine::max() == 0xffffffffu;
template<class Engine> constexpr bool has_64_bits = Engine::min() == 0 && Engine::max() == ~uint64_t(0);

} // namespace detail

// A random integer in [0, n), by Lemire's method. It draws at least once, even when n is 1.
template<class Engine> uint64_t random_below(Engine &engine, uint64_t n)
{
    static_assert(detail::has_32_bits<Engine> || detail::has_64_bits<Engine>, "a 32-bit or 64-bit engine");
    assert(n > 0);
    if constexpr (detail::has_32_bits<Engine>) {
        assert(n <= (uint64_t(1) << 32));
        uint64_t product = uint64_t(engine()) * n;
        uint64_t rest    = product & 0xffffffffu;
        if (rest < n) {
            const uint64_t threshold = ((uint64_t(1) << 32) - n) % n;
            while (rest < threshold) {
                product = uint64_t(engine()) * n;
                rest    = product & 0xffffffffu;
            }
        }
        return product >> 32;
    } else {
        uint64_t rest;
        uint64_t high = detail::multiply_high(engine(), n, rest);
        if (rest < n) {
            const uint64_t threshold = (0 - n) % n;
            while (rest < threshold)
                high = detail::multiply_high(engine(), n, rest);
        }
        return high;
    }
}

// A random integer between low and high, both included, in either order.
template<class Engine> int random_between(Engine &engine, int low, int high)
{
    if (low > high)
        std::swap(low, high);
    const uint64_t count = uint64_t(int64_t(high) - int64_t(low)) + 1;
    // The whole int range takes the low 32 bits of one draw, as MSVC's library does.
    const uint64_t offset = count == (uint64_t(1) << 32) ? uint64_t(uint32_t(engine())) : random_below(engine, count);
    return int(int64_t(low) + int64_t(offset));
}

// A random double in [0, 1) with 53 random bits, as generate_canonical<double, 53> builds it in MSVC's library.
template<class Engine> double random_unit(Engine &engine)
{
    static_assert(detail::has_32_bits<Engine> || detail::has_64_bits<Engine>, "a 32-bit or 64-bit engine");
    uint64_t bits;
    if constexpr (detail::has_32_bits<Engine>) {
        bits = uint64_t(engine()) >> 11;
        bits += uint64_t(engine()) << 21;
    } else
        bits = engine() >> 11;
    return double(bits) * 0x1p-53;
}

// A random double from low up to, not including, high; with the bounds reversed, from high exclusive to low.
template<class Engine> double random_between(Engine &engine, double low, double high)
{
    // Stored apart from the addition, so no compiler fuses the two into one multiply-add, which rounds differently
    // and is the default on arm64.
    const volatile double scaled = random_unit(engine) * (high - low);
    return scaled + low;
}

// Shuffles [first, last) by a forward Fisher-Yates pass, as std::shuffle does in MSVC's library.
template<class RandomIt, class Engine> void shuffle(RandomIt first, RandomIt last, Engine &engine)
{
    const auto size = uint64_t(std::distance(first, last));
    for (uint64_t target = 1; target < size; ++target) {
        const uint64_t other = random_below(engine, target + 1);
        if (other != target) {
            using std::swap;
            swap(*(first + target), *(first + other));
        }
    }
}

// Copies count elements of [first, last) to out, keeping their order, by selection sampling as std::sample does in
// MSVC's library for a forward range: one draw for every element of the range, none when count is 0.
template<class ForwardIt, class OutputIt, class Engine>
OutputIt sample(ForwardIt first, ForwardIt last, OutputIt out, uint64_t count, Engine &engine)
{
    if (count == 0)
        return out;
    for (auto remaining = uint64_t(std::distance(first, last)); remaining > 0; ++first, --remaining)
        if (random_below(engine, remaining) < count) {
            --count;
            *out++ = *first;
        }
    return out;
}

} // namespace portable
} // namespace Slic3r
