#pragma once

// Vertex welding for the texture bake pipeline. The pipeline works on non-indexed triangle soup, so
// a shared point exists once per incident triangle with float noise between the copies; welding maps
// each quantised position to one integer id.
//
// The three grids below are deliberately not unified - changing one at a call site changes
// watertightness. 100 um matches the precision files are written with; 10 um keeps small fillet
// vertices distinct (they merge at 100 um, giving needle artifacts after displacement) while still
// absorbing float noise; 1 um is what collapse positioning needs.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "../Point.hpp"

namespace Slic3r {
namespace TextureBake {

// Memory for the scratch arrays. Every stage of a bake allocates arrays of hundreds of megabytes and
// frees them again, and a block that large goes back to the system when freed: the next one is new
// memory, which the kernel zeroes a page at a time on first touch. Over a bake that was a sixth of all
// the CPU time it took. While a ScratchCache is alive, a freed large block is kept instead and handed
// to the next request it fits; the last one to go releases them all.
void *scratch_allocate(size_t bytes);
void  scratch_deallocate(void *p, size_t bytes) noexcept;
class ScratchCache
{
public:
    ScratchCache();
    ~ScratchCache();
    ScratchCache(const ScratchCache &)            = delete;
    ScratchCache &operator=(const ScratchCache &) = delete;
};

// A vector that leaves its elements uninitialised when sized, for the stages' big scratch arrays. Sizing
// a std::vector zero-fills it on one thread, and on a refined soup that first touch is where most of
// the page faults land: hundreds of megabytes faulted in one page at a time while every other core
// waits. Left to the parallel loop that writes it first, the faults spread over every core.
template<class T> struct NoInitAllocator : std::allocator<T>
{
    template<class U> struct rebind
    {
        using other = NoInitAllocator<U>;
    };
    NoInitAllocator() noexcept = default;
    template<class U> NoInitAllocator(const NoInitAllocator<U> &) noexcept {}
    T *allocate(size_t n) { return static_cast<T *>(scratch_allocate(n * sizeof(T))); }
    void deallocate(T *p, size_t n) noexcept { scratch_deallocate(p, n * sizeof(T)); }
    template<class U> void construct(U *p) noexcept(std::is_nothrow_default_constructible<U>::value)
    {
        ::new (static_cast<void *>(p)) U;
    }
    template<class U, class... Args> void construct(U *p, Args &&...args)
    {
        ::new (static_cast<void *>(p)) U(std::forward<Args>(args)...);
    }
};
template<class T> using ScratchVector = std::vector<T, NoInitAllocator<T>>;

// A scratch vector of `n` copies of `value`, written in parallel.
template<class T> ScratchVector<T> scratch_filled(size_t n, const T &value)
{
    ScratchVector<T> out(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, n, size_t(1) << 16), [&](const tbb::blocked_range<size_t> &r) {
        std::fill(out.begin() + ptrdiff_t(r.begin()), out.begin() + ptrdiff_t(r.end()), value);
    });
    return out;
}

// Sizes `v` to `n`, moving what it holds in parallel when it has to grow: a std::vector moves its
// elements on one thread, and the subdivision's vertex arrays reach hundreds of megabytes.
template<class T> void scratch_grow(ScratchVector<T> &v, size_t n)
{
    if (n <= v.capacity()) {
        v.resize(n);
        return;
    }
    ScratchVector<T> grown;
    grown.reserve(std::max(n, v.capacity() + v.capacity() / 2));
    grown.resize(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, v.size(), size_t(1) << 16), [&](const tbb::blocked_range<size_t> &r) {
        std::copy(v.begin() + ptrdiff_t(r.begin()), v.begin() + ptrdiff_t(r.end()), grown.begin() + ptrdiff_t(r.begin()));
    });
    v.swap(grown);
}

static constexpr double WELD_GRID_EXPORT     = 1e4; // 100 um
static constexpr double WELD_GRID_GEOMETRY   = 1e5; // 10 um
static constexpr double WELD_GRID_DECIMATION = 1e6; // 1 um

// Round half toward positive infinity. Quantised coordinates hit exact halves often enough that the
// tie rule matters.
inline int64_t grid_round(double v) { return int64_t(std::floor(v + 0.5)); }

// Open-addressing table, linear probing: no allocation per lookup, exact integer key comparison.
// Values must be non-negative; -1 is the empty sentinel and what get() returns on a miss.
//
// Key and value live together in one 32-byte cell. They used to be four parallel arrays, which made a
// single probe touch four cache lines - and probing this table was 13% of a whole bake, because every
// stage welds the full soup through it.
class QuantizedPointMap
{
public:
    explicit QuantizedPointMap(double quant, size_t expected = 256) : m_quant(quant)
    {
        size_t       cap    = 16;
        const size_t target = std::max<size_t>(16, size_t(std::ceil(double(expected) / 0.6)));
        while (cap < target)
            cap *= 2;
        alloc(cap);
    }

    size_t size() const { return m_size; }
    // Whether the last get_or_set() inserted rather than found.
    bool   inserted() const { return m_inserted; }

    int get(float x, float y, float z)
    {
        return m_cells[slot(grid_round(double(x) * m_quant), grid_round(double(y) * m_quant),
                            grid_round(double(z) * m_quant))].val;
    }
    int get(const Vec3f &p) { return get(p.x(), p.y(), p.z()); }

    // The value already stored for this position's grid cell; if there is none, store `value` and
    // return it. inserted() then says which of the two happened.
    int get_or_set(float x, float y, float z, int value)
    {
        return get_or_set_key(grid_round(double(x) * m_quant), grid_round(double(y) * m_quant),
                              grid_round(double(z) * m_quant), value);
    }
    int get_or_set(const Vec3f &p, int value) { return get_or_set(p.x(), p.y(), p.z(), value); }

    // The same table as a set of integer tuples (edge marking, midpoint cache). Quantisation is
    // bypassed: routing ids through the float overloads loses precision above 2^24.
    int get_key(int64_t a, int64_t b, int64_t c) { return m_cells[slot(a, b, c)].val; }
    int get_or_set_key(int64_t a, int64_t b, int64_t c, int value)
    {
        const size_t i = slot(a, b, c);
        Cell        &cell = m_cells[i];
        if (cell.val != -1) {
            m_inserted = false;
            return cell.val;
        }
        cell.qx = a; cell.qy = b; cell.qz = c;
        cell.val   = value;
        m_inserted = true;
        if (++m_size > size_t(double(m_cap) * 0.7))
            grow();
        return value;
    }

private:
    struct Cell
    {
        int64_t qx = 0, qy = 0, qz = 0;
        int32_t val = -1;
    };

    void alloc(size_t cap)
    {
        m_cap  = cap;
        m_mask = cap - 1;
        m_cells.assign(cap, Cell{});
    }

    size_t slot(int64_t qx, int64_t qy, int64_t qz) const
    {
        // Unsigned multiplies: the signed versions overflowed on nearly every key, which is undefined
        // behaviour. The resulting bits are identical on every target OrcaSlicer builds for.
        //
        // A stronger 64-bit finalizer was tried and measured no faster - the probing that shows up in a
        // profile is subdivide's parallel mark count, spread over every core, not long probe chains.
        uint32_t h = (uint32_t(qx) * 0x9E3779B1u) ^ (uint32_t(qy) * 0x85EBCA77u) ^ (uint32_t(qz) * 0xC2B2AE3Du);
        h ^= h >> 15;
        size_t i = size_t(h) & m_mask;
        // Equality is checked against the stored 64-bit keys, so truncating to 32 bits for the hash
        // costs collisions at worst, never a wrong answer.
        while (m_cells[i].val != -1) {
            const Cell &c = m_cells[i];
            if (c.qx == qx && c.qy == qy && c.qz == qz)
                return i;
            i = (i + 1) & m_mask;
        }
        return i;
    }

    void grow()
    {
        std::vector<Cell> old = std::move(m_cells);
        alloc(m_cap * 2);
        for (const Cell &c : old)
            if (c.val != -1)
                m_cells[slot(c.qx, c.qy, c.qz)] = c;
    }

    double            m_quant;
    size_t            m_cap = 0, m_mask = 0, m_size = 0;
    bool              m_inserted = false;
    std::vector<Cell> m_cells;
};

// Three consecutive entries per triangle. The indexers turn this into shared vertices where a stage
// needs adjacency.
struct TriSoup
{
    ScratchVector<Vec3f> pos;
    ScratchVector<Vec3f> nrm;            // parallel to pos
    ScratchVector<float> exclude_weight; // parallel to pos; empty when nothing is excluded
    // Optional, parallel to pos: an id per corner, with corners of one id at bit-identical positions
    // (corners of different ids may share a position too). A stage that has the soup indexed leaves it
    // here, so the next stage's weld works on the ids' positions rather than on every corner. Cleared
    // by anything that moves corners apart or reorders them without rewriting it.
    ScratchVector<int> vid;
    size_t             vid_count = 0;
    // When non-zero, the ids are already a weld on this grid: corners of one id share a cell of it,
    // and corners of different ids do not. A weld on the same grid then has nothing left to find; the
    // bit-identical promise above does not hold, so any other weld ignores the ids.
    double             vid_grid = 0.0;

    size_t triangle_count() const { return pos.size() / 3; }
    bool   empty() const { return pos.empty(); }
};

// Assign each vertex the sequential id of its quantised position, first occurrence winning: the ids
// are exactly what one get_or_set() per position, in order, hands out. Done in parallel, because each
// stage of a bake welds the whole refined soup and a serial weld of it was most of a bake's wall time.
struct WeldResult
{
    ScratchVector<int> vertex_id;  // per position
    ScratchVector<int> first;      // per id, the first position that has it
    int              unique_count = 0;
};
WeldResult weld_vertices(const Vec3f *positions, size_t count, double quant);
template<class Alloc> WeldResult weld_vertices(const std::vector<Vec3f, Alloc> &positions, double quant)
{
    return weld_vertices(positions.data(), positions.size(), quant);
}
// The same, from a soup that carries corner ids (TriSoup::vid): the ids' positions are welded and the
// corners follow their ids, which gives the same result as welding every corner. Without ids, the above.
WeldResult weld_vertices(const TriSoup &soup, double quant);

// Every vertex's corners, in the corners' order: vertex v's are list[start[v]] up to list[start[v + 1]].
// A per-vertex sum over them adds in the order one walk over the corners would, so it can run in
// parallel and still come out the same to the bit.
struct CornerFans
{
    ScratchVector<uint32_t> start, list;
};
CornerFans corner_fans(const int *vertex_of_corner, size_t corner_count, size_t vertex_count);

} // namespace TextureBake
} // namespace Slic3r
