#pragma once

#include <boost/polygon/polygon.hpp>
#ifdef _MSC_VER
// Suppress warning C4146: unary minus operator applied to unsigned type, result still unsigned
#pragma warning(push)
#pragma warning(disable : 4146)
#endif // _MSC_VER
#include <boost/polygon/voronoi.hpp>
#ifdef _MSC_VER
#pragma warning(pop)
#endif // _MSC_VER

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

#include "libslic3r/PortableRandom.hpp"

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

namespace Slic3r::Geometry {

// The big integer that Boost's Voronoi builder computes the circle events with when doubles are not exact enough.
//
// Generating the walls spent a third of its time in Boost's own extended_int<64>, which copies its 64 chunks of 32 bits
// on each operation, however few are in use, and multiplies them one by one. This class holds the same chunks, so it
// rounds to the same doubles and gives the same diagrams, but it copies the chunks in use and multiplies two at a time.
class VoronoiInt
{
public:
    static constexpr size_t max_chunks = 64;

    VoronoiInt() {}
    VoronoiInt(int32_t value) : VoronoiInt(int64_t(value)) {}
    VoronoiInt(int64_t value)
    {
        const uint64_t magnitude = value < 0 ? 0 - uint64_t(value) : uint64_t(value);
        m_chunks[0] = uint32_t(magnitude);
        m_chunks[1] = uint32_t(magnitude >> 32);
        const int32_t size = m_chunks[1] ? 2 : m_chunks[0] ? 1 : 0;
        m_count = value < 0 ? -size : size;
    }
    VoronoiInt(const VoronoiInt &other) { *this = other; }
    VoronoiInt &operator=(const VoronoiInt &other)
    {
        m_count = other.m_count;
        // In steps of a fixed size, as they compile to plain loads and stores.
        constexpr size_t step = 4;
        static_assert(max_chunks % step == 0);
        for (size_t i = 0; i < other.size(); i += step)
            std::memmove(m_chunks + i, other.m_chunks + i, step * sizeof(uint32_t));
        return *this;
    }

    // The number of chunks in use, negative for a negative number.
    int32_t         count() const { return m_count; }
    size_t          size() const { return size_t(m_count < 0 ? -m_count : m_count); }
    const uint32_t *chunks() const { return m_chunks; }

    VoronoiInt operator-() const
    {
        VoronoiInt out(*this);
        out.m_count = -out.m_count;
        return out;
    }

    VoronoiInt operator+(const VoronoiInt &other) const
    {
        if (m_count == 0)
            return other;
        if (other.m_count == 0)
            return *this;
        VoronoiInt out;
        (m_count > 0) == (other.m_count > 0) ? out.set_sum(*this, other) : out.set_difference(*this, other);
        if (m_count < 0)
            out.m_count = -out.m_count;
        return out;
    }

    VoronoiInt operator-(const VoronoiInt &other) const
    {
        if (m_count == 0)
            return -other;
        if (other.m_count == 0)
            return *this;
        VoronoiInt out;
        (m_count > 0) == (other.m_count > 0) ? out.set_difference(*this, other) : out.set_sum(*this, other);
        if (m_count < 0)
            out.m_count = -out.m_count;
        return out;
    }

    VoronoiInt operator*(const VoronoiInt &other) const
    {
        VoronoiInt out;
        out.m_count = 0;
        if (m_count != 0 && other.m_count != 0) {
            out.set_product(*this, other);
            if ((m_count > 0) != (other.m_count > 0))
                out.m_count = -out.m_count;
        }
        return out;
    }
    VoronoiInt operator*(int32_t other) const { return *this * VoronoiInt(other); }
    VoronoiInt operator*(int64_t other) const { return *this * VoronoiInt(other); }

    // The number is about first * 2^second: first holds the three highest chunks.
    std::pair<double, int> p() const
    {
        constexpr double chunk_range = 4294967296.;
        const size_t     size        = this->size();
        double           value       = 0.;
        for (size_t i = 0; i < std::min<size_t>(size, 3); ++i)
            value = value * chunk_range + double(m_chunks[size - 1 - i]);
        return { m_count < 0 ? -value : value, size > 3 ? int(size - 3) * 32 : 0 };
    }

private:
    // These work with the magnitudes, and leave this number positive when a is the greater one.
    void set_sum(const VoronoiInt &a, const VoronoiInt &b)
    {
        const VoronoiInt &longer  = a.size() < b.size() ? b : a;
        const VoronoiInt &shorter = a.size() < b.size() ? a : b;
        size_t            size    = longer.size();
        uint64_t          carry   = 0;
        size_t            i       = 0;
        for (; i < shorter.size(); ++i) {
            carry += uint64_t(longer.m_chunks[i]) + shorter.m_chunks[i];
            m_chunks[i] = uint32_t(carry);
            carry >>= 32;
        }
        for (; i < size; ++i) {
            carry += longer.m_chunks[i];
            m_chunks[i] = uint32_t(carry);
            carry >>= 32;
        }
        if (carry != 0 && size != max_chunks)
            m_chunks[size++] = uint32_t(carry);
        this->set_count(size);
    }

    void set_difference(const VoronoiInt &a, const VoronoiInt &b)
    {
        size_t size_a = a.size(), size_b = b.size();
        bool   a_is_greater = size_a > size_b;
        if (size_a == size_b) {
            // Leave out the highest chunks that are the same.
            while (size_a > 0 && a.m_chunks[size_a - 1] == b.m_chunks[size_a - 1])
                --size_a;
            if (size_a == 0) {
                m_count = 0;
                return;
            }
            size_b       = size_a;
            a_is_greater = a.m_chunks[size_a - 1] > b.m_chunks[size_a - 1];
        }
        const uint32_t *greater      = a_is_greater ? a.m_chunks : b.m_chunks;
        const uint32_t *smaller      = a_is_greater ? b.m_chunks : a.m_chunks;
        const size_t    size         = a_is_greater ? size_a : size_b;
        const size_t    size_smaller = a_is_greater ? size_b : size_a;
        uint64_t        borrow       = 0;
        size_t          i            = 0;
        for (; i < size_smaller; ++i) {
            const uint64_t chunk = uint64_t(greater[i]) - smaller[i] - borrow;
            m_chunks[i] = uint32_t(chunk);
            borrow      = chunk >> 63;
        }
        for (; i < size; ++i) {
            const uint64_t chunk = uint64_t(greater[i]) - borrow;
            m_chunks[i] = uint32_t(chunk);
            borrow      = chunk >> 63;
        }
        // Like extended_int, drops one empty chunk at most: p() rounds by the number of chunks.
        this->set_count(m_chunks[size - 1] ? size : size - 1);
        if (!a_is_greater)
            m_count = -m_count;
    }

    void set_product(const VoronoiInt &a, const VoronoiInt &b)
    {
        const size_t size_a = a.size(), size_b = b.size();
        size_t       size   = size_a + size_b;
        const size_t pairs_a = (size_a + 1) / 2, pairs_b = (size_b + 1) / 2;
        if (2 * (pairs_a + pairs_b) <= max_chunks) {
            // Two chunks at a time.
            uint64_t carry = 0;
            for (size_t j = 0; j < pairs_b; ++j)
                this->set_pair(j, multiply_add(a.pair(0), b.pair(j), 0, carry));
            this->set_pair(pairs_b, carry);
            for (size_t i = 1; i < pairs_a; ++i) {
                const uint64_t factor = a.pair(i);
                carry = 0;
                for (size_t j = 0; j < pairs_b; ++j)
                    this->set_pair(i + j, multiply_add(factor, b.pair(j), this->pair(i + j), carry));
                this->set_pair(i + pairs_b, carry);
            }
            if (m_chunks[size - 1] == 0)
                --size;
        } else {
            // Like extended_int, a product too long for the chunks loses the highest ones.
            const bool fits = size <= max_chunks;
            size = std::min(size, max_chunks);
            std::fill_n(m_chunks, size, 0);
            for (size_t i = 0; i < size_a; ++i) {
                uint64_t carry = 0;
                for (size_t j = 0; j < size_b && i + j < size; ++j) {
                    carry += uint64_t(a.m_chunks[i]) * b.m_chunks[j] + m_chunks[i + j];
                    m_chunks[i + j] = uint32_t(carry);
                    carry >>= 32;
                }
                if (i + size_b < size)
                    m_chunks[i + size_b] = uint32_t(carry);
            }
            if (fits && m_chunks[size - 1] == 0)
                --size;
        }
        this->set_count(size);
    }

    // The low 64 bits of a * b + c + carry; the high ones go to carry.
    static uint64_t multiply_add(uint64_t a, uint64_t b, uint64_t c, uint64_t &carry)
    {
#ifdef __SIZEOF_INT128__
        const unsigned __int128 sum = (unsigned __int128)(a) * b + c + carry;
        carry = uint64_t(sum >> 64);
        return uint64_t(sum);
#else
#if defined(_MSC_VER) && defined(_M_X64)
        uint64_t high;
        uint64_t low = _umul128(a, b, &high);
#else
        uint64_t low;
        uint64_t high = portable::detail::multiply_high(a, b, low);
#endif
        low += c;
        high += low < c;
        low += carry;
        high += low < carry;
        carry = high;
        return low;
#endif
    }

    // Two chunks as one number.
    uint64_t pair(size_t i) const { return m_chunks[2 * i] | (uint64_t(m_chunks[2 * i + 1]) << 32); }
    void     set_pair(size_t i, uint64_t value)
    {
        m_chunks[2 * i]     = uint32_t(value);
        m_chunks[2 * i + 1] = uint32_t(value >> 32);
    }

    // Sets the number of chunks in use, and clears the other half of the last pair, as pair() reads it.
    void set_count(size_t size)
    {
        if (size % 2 != 0)
            m_chunks[size] = 0;
        m_count = int32_t(size);
    }

    // The lowest chunk first.
    uint32_t m_chunks[max_chunks];
    int32_t  m_count { 0 };
};

// Boost's Voronoi builder tests the signs through these.
inline bool is_pos(const VoronoiInt &value) { return value.count() > 0; }
inline bool is_neg(const VoronoiInt &value) { return value.count() < 0; }
inline bool is_zero(const VoronoiInt &value) { return value.count() == 0; }

// Boost's types for integer coordinates, with VoronoiInt in place of extended_int.
struct VoronoiTypes : boost::polygon::detail::voronoi_ctype_traits<boost::polygon::detail::int32>
{
    using big_int_type = VoronoiInt;
    struct to_fpt_converter_type : boost::polygon::detail::type_converter_fpt
    {
        using boost::polygon::detail::type_converter_fpt::operator();
        double operator()(const VoronoiInt &value) const
        {
            const auto [fraction, exponent] = value.p();
            return std::ldexp(fraction, exponent);
        }
    };
    struct to_efpt_converter_type
    {
        efpt_type operator()(const VoronoiInt &value) const
        {
            const auto [fraction, exponent] = value.p();
            return efpt_type(fraction, exponent);
        }
    };
};

using VoronoiBuilder = boost::polygon::voronoi_builder<boost::polygon::detail::int32, VoronoiTypes>;

} // namespace Slic3r::Geometry
