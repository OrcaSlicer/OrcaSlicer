#include "TextureBakeIndex.hpp"
#include "libslic3r/Point.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

namespace Slic3r {
namespace TextureBake {

namespace {

constexpr int      BUCKET_BITS = 12;
constexpr uint32_t BUCKETS     = 1u << BUCKET_BITS;
constexpr size_t   CHUNK       = size_t(1) << 16;

// A position's grid cell, as offsets from the lowest cell of the whole input, which fit 32 bits for
// anything a printer can hold. Packed with the position's index, so a bucket is welded from one
// contiguous run rather than from reads all over the input.
struct Key
{
    uint32_t x, y, z, index;
};

uint32_t bucket_of(uint32_t x, uint32_t y, uint32_t z)
{
    uint64_t h = uint64_t(x) * 0x9E3779B97F4A7C15ull ^ uint64_t(y) * 0xC2B2AE3D27D4EB4Full ^
                 uint64_t(z) * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    return uint32_t(h >> (64 - BUCKET_BITS));
}

// One bucket's table: open addressing on the packed key, small enough to stay in cache.
class BucketTable
{
public:
    explicit BucketTable(size_t expected)
    {
        size_t cap = 16;
        while (cap < expected * 2)
            cap *= 2;
        m_mask = cap - 1;
        m_cells.assign(cap, Cell{ 0, 0, 0, -1 });
    }
    // The value already stored for this key, or `value` after storing it.
    int get_or_set(const Key &k, int value)
    {
        uint32_t h = k.x * 0x85EBCA77u ^ k.y * 0xC2B2AE3Du ^ k.z * 0x27D4EB2Fu;
        h ^= h >> 15;
        for (size_t i = h & m_mask;; i = (i + 1) & m_mask) {
            Cell &c = m_cells[i];
            if (c.val == -1) {
                c = { k.x, k.y, k.z, value };
                return value;
            }
            if (c.x == k.x && c.y == k.y && c.z == k.z)
                return c.val;
        }
    }

private:
    struct Cell
    {
        uint32_t x, y, z;
        int32_t  val;
    };
    size_t            m_mask = 0;
    std::vector<Cell> m_cells;
};

// Ids from `rep`, each position's first position with its key: in the order the first positions come.
void number_by_first(WeldResult &out, size_t n)
{
    ScratchVector<int> &rep  = out.vertex_id;
    const size_t      chunks = (n + CHUNK - 1) / CHUNK;
    std::vector<int>  chunk_first(chunks + 1, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c) {
            int k = 0;
            for (size_t i = c * CHUNK, e = std::min(n, i + CHUNK); i < e; ++i)
                k += rep[i] == int(i);
            chunk_first[c + 1] = k;
        }
    });
    for (size_t c = 0; c < chunks; ++c)
        chunk_first[c + 1] += chunk_first[c];
    out.unique_count = chunk_first[chunks];
    out.first.resize(size_t(out.unique_count));
    // A first position's slot in `rep` is overwritten with its id only after every later position
    // has read it, so the ids go into a map of their own first.
    ScratchVector<int> id_of_first(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c) {
            int id = chunk_first[c];
            for (size_t i = c * CHUNK, e = std::min(n, i + CHUNK); i < e; ++i)
                if (rep[i] == int(i)) {
                    out.first[size_t(id)] = int(i);
                    id_of_first[i]        = id++;
                }
        }
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, n), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t i = r.begin(); i < r.end(); ++i)
            rep[i] = id_of_first[size_t(rep[i])];
    });
}

// Blocks below this go straight to the heap, which reuses them anyway.
constexpr size_t SCRATCH_CACHED_MIN = size_t(1) << 20;
// What may be kept at once. Measured on a 2 M triangle bake: 256 MB took a twentieth off its time for
// a twentieth more memory at the peak; twice that bought little more for four times the memory.
constexpr size_t SCRATCH_CACHED_MAX = size_t(256) << 20;
// Aligned for anything the arrays hold, Eigen's vectorised types included.
constexpr std::align_val_t SCRATCH_ALIGN{ 64 };

// A large block's size rounded up to one of a few steps per power of two, so arrays of one length share
// a size and a block freed by one stage fits the same array in the next.
size_t scratch_block_size(size_t bytes)
{
    size_t step = 1;
    while (step * 8 <= bytes)
        step *= 2;
    return (bytes + step - 1) / step * step;
}

struct ScratchPool
{
    struct Block
    {
        size_t   size;
        uint64_t freed; // when, by a counter: the oldest goes first
        void    *p;
    };
    std::mutex         mutex;
    int                users = 0;
    uint64_t           clock = 0;
    size_t             held  = 0;
    std::vector<Block> blocks; // a handful
};
ScratchPool &scratch_pool()
{
    static ScratchPool pool;
    return pool;
}

} // namespace

void *scratch_allocate(size_t bytes)
{
    if (bytes < SCRATCH_CACHED_MIN)
        return ::operator new(bytes, SCRATCH_ALIGN);
    const size_t size = scratch_block_size(bytes);
    {
        ScratchPool                &pool = scratch_pool();
        std::lock_guard<std::mutex> lock(pool.mutex);
        // The smallest block that fits, up to twice the size: much more would hold memory the request
        // never uses.
        auto best = pool.blocks.end();
        for (auto it = pool.blocks.begin(); it != pool.blocks.end(); ++it)
            if (it->size >= size && it->size <= 2 * size && (best == pool.blocks.end() || it->size < best->size))
                best = it;
        if (best != pool.blocks.end()) {
            void *p = best->p;
            pool.held -= best->size;
            pool.blocks.erase(best);
            return p;
        }
    }
    return ::operator new(size, SCRATCH_ALIGN);
}

void scratch_deallocate(void *p, size_t bytes) noexcept
{
    if (p == nullptr)
        return;
    std::vector<void *> released;
    if (bytes >= SCRATCH_CACHED_MIN) {
        ScratchPool                &pool = scratch_pool();
        std::lock_guard<std::mutex> lock(pool.mutex);
        const size_t                size = scratch_block_size(bytes); // what it is at least
        if (pool.users > 0) {
            pool.blocks.push_back({ size, ++pool.clock, p });
            pool.held += size;
            p = nullptr;
            // Over the limit, the oldest go, which may be the one just kept if it alone is over.
            while (pool.held > SCRATCH_CACHED_MAX) {
                auto oldest = std::min_element(pool.blocks.begin(), pool.blocks.end(),
                                               [](const ScratchPool::Block &a, const ScratchPool::Block &b) { return a.freed < b.freed; });
                pool.held -= oldest->size;
                released.push_back(oldest->p);
                pool.blocks.erase(oldest);
            }
        }
    }
    if (p != nullptr)
        released.push_back(p);
    for (void *r : released)
        ::operator delete(r, SCRATCH_ALIGN);
}

ScratchCache::ScratchCache()
{
    ScratchPool                &pool = scratch_pool();
    std::lock_guard<std::mutex> lock(pool.mutex);
    ++pool.users;
}

ScratchCache::~ScratchCache()
{
    std::vector<ScratchPool::Block> released;
    {
        ScratchPool                &pool = scratch_pool();
        std::lock_guard<std::mutex> lock(pool.mutex);
        if (--pool.users == 0) {
            released.swap(pool.blocks);
            pool.held = 0;
        }
    }
    for (const ScratchPool::Block &b : released)
        ::operator delete(b.p, SCRATCH_ALIGN);
}

WeldResult weld_vertices(const Vec3f *positions, size_t position_count, double quant)
{
    WeldResult   out;
    const size_t n = position_count;
    out.vertex_id.resize(n);
    if (n == 0)
        return out;

    // The grid's extent, which says whether the cells fit the packed keys.
    struct Range
    {
        int64_t lo[3] = { std::numeric_limits<int64_t>::max(), std::numeric_limits<int64_t>::max(),
                          std::numeric_limits<int64_t>::max() };
        int64_t hi[3] = { std::numeric_limits<int64_t>::min(), std::numeric_limits<int64_t>::min(),
                          std::numeric_limits<int64_t>::min() };
    };
    const auto cell = [quant](float v) { return grid_round(double(v) * quant); };
    const Range range = n < (size_t(1) << 16) ? Range{} : tbb::parallel_reduce(
        tbb::blocked_range<size_t>(0, n), Range{},
        [&](const tbb::blocked_range<size_t> &r, Range acc) {
            for (size_t i = r.begin(); i < r.end(); ++i)
                for (int k = 0; k < 3; ++k) {
                    const int64_t q = cell(positions[i][k]);
                    acc.lo[k]       = std::min(acc.lo[k], q);
                    acc.hi[k]       = std::max(acc.hi[k], q);
                }
            return acc;
        },
        [](Range a, const Range &b) {
            for (int k = 0; k < 3; ++k) {
                a.lo[k] = std::min(a.lo[k], b.lo[k]);
                a.hi[k] = std::max(a.hi[k], b.hi[k]);
            }
            return a;
        });
    bool packable = n >= (size_t(1) << 16);
    for (int k = 0; packable && k < 3; ++k)
        packable = range.hi[k] - range.lo[k] < int64_t(std::numeric_limits<uint32_t>::max());

    // Small or vast inputs: one table, in order.
    if (!packable) {
        QuantizedPointMap map(quant, n);
        for (size_t i = 0; i < n; ++i) {
            const int id = map.get_or_set(positions[i], int(out.first.size()));
            if (map.inserted())
                out.first.push_back(int(i));
            out.vertex_id[i] = id;
        }
        out.unique_count = int(out.first.size());
        return out;
    }

    const auto key_of = [&](size_t i) {
        const Vec3f &p = positions[i];
        return Key{ uint32_t(cell(p.x()) - range.lo[0]), uint32_t(cell(p.y()) - range.lo[1]),
                    uint32_t(cell(p.z()) - range.lo[2]), uint32_t(i) };
    };

    // 1. Every position into a bucket by its key, keeping the positions' order within each bucket:
    // chunks are counted, then scattered, in order.
    const size_t                       chunks = (n + CHUNK - 1) / CHUNK;
    std::vector<std::vector<uint32_t>> count(chunks, std::vector<uint32_t>(BUCKETS));
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            for (size_t i = c * CHUNK, e = std::min(n, i + CHUNK); i < e; ++i) {
                const Key k = key_of(i);
                ++count[c][bucket_of(k.x, k.y, k.z)];
            }
    });
    std::vector<size_t> bucket_start(BUCKETS + 1, 0);
    {
        size_t at = 0;
        for (uint32_t b = 0; b < BUCKETS; ++b) {
            bucket_start[b] = at;
            for (size_t c = 0; c < chunks; ++c) {
                const uint32_t k = count[c][b];
                count[c][b]      = uint32_t(at); // now where chunk c's run of bucket b starts
                at += k;
            }
        }
        bucket_start[BUCKETS] = at;
    }
    ScratchVector<Key> keys(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            for (size_t i = c * CHUNK, e = std::min(n, i + CHUNK); i < e; ++i) {
                const Key k = key_of(i);
                keys[count[c][bucket_of(k.x, k.y, k.z)]++] = k;
            }
    });
    count = {};

    // 2. Each bucket welded on its own. Its positions come in order, so the first one of each key is
    // the first in the whole input: `rep` holds that position for every position.
    ScratchVector<int> &rep = out.vertex_id;
    tbb::parallel_for(tbb::blocked_range<uint32_t>(0, BUCKETS, 1), [&](const tbb::blocked_range<uint32_t> &r) {
        for (uint32_t b = r.begin(); b < r.end(); ++b) {
            const size_t lo = bucket_start[b], hi = bucket_start[b + 1];
            BucketTable  table(hi - lo);
            for (size_t k = lo; k < hi; ++k)
                rep[keys[k].index] = table.get_or_set(keys[k], int(keys[k].index));
        }
    });
    keys = {};

    // 3. Ids in the order the first positions come in, which is the serial weld's order.
    number_by_first(out, n);
    return out;
}

WeldResult weld_vertices(const TriSoup &soup, double quant)
{
    const size_t n = soup.pos.size();
    const size_t m = soup.vid_count;
    if (soup.vid.size() != n || m == 0 || n < (size_t(1) << 16) || (soup.vid_grid != 0.0 && soup.vid_grid != quant))
        return weld_vertices(soup.pos, quant);

    constexpr uint32_t NONE = std::numeric_limits<uint32_t>::max();
    const auto         lower_to = [](std::atomic<uint32_t> &a, uint32_t v) {
        uint32_t cur = a.load(std::memory_order_relaxed);
        while (v < cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {}
    };
    // Each id's first corner, and its position: every corner of the id is there.
    ScratchVector<std::atomic<uint32_t>> first_of_id(m);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            first_of_id[v].store(NONE, std::memory_order_relaxed);
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, n), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            lower_to(first_of_id[size_t(soup.vid[c])], uint32_t(c));
    });
    if (soup.vid_grid == quant) {
        // The ids are the groups: only their numbering, by first corner, is left to do.
        WeldResult out;
        out.vertex_id.resize(n);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, n), [&](const tbb::blocked_range<size_t> &r) {
            for (size_t c = r.begin(); c < r.end(); ++c)
                out.vertex_id[c] = int(first_of_id[size_t(soup.vid[c])].load(std::memory_order_relaxed));
        });
        number_by_first(out, n);
        return out;
    }
    // An id no corner has takes corner 0's position: it joins that position's group and, having no
    // first corner, changes nothing there.
    ScratchVector<Vec3f> id_pos(m);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v) {
            const uint32_t c = first_of_id[v].load(std::memory_order_relaxed);
            id_pos[v]        = soup.pos[c == NONE ? 0 : c];
        }
    });
    const WeldResult by_id = weld_vertices(id_pos, quant);

    // The first corner of each position, over the ids at it; then every corner's.
    ScratchVector<std::atomic<uint32_t>> first_of_group(size_t(by_id.unique_count));
    tbb::parallel_for(tbb::blocked_range<size_t>(0, first_of_group.size()), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t g = r.begin(); g < r.end(); ++g)
            first_of_group[g].store(NONE, std::memory_order_relaxed);
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, m), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            lower_to(first_of_group[size_t(by_id.vertex_id[v])], first_of_id[v].load(std::memory_order_relaxed));
    });
    WeldResult out;
    out.vertex_id.resize(n);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, n), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            out.vertex_id[c] = int(first_of_group[size_t(by_id.vertex_id[size_t(soup.vid[c])])].load(std::memory_order_relaxed));
    });
    number_by_first(out, n);
    return out;
}

CornerFans corner_fans(const int *vertex_of_corner, size_t corner_count, size_t vertex_count)
{
    CornerFans out;
    out.start.resize(vertex_count + 1); // written in full by either path
    out.list.resize(corner_count);
    if (corner_count < (size_t(1) << 16)) {
        std::fill(out.start.begin(), out.start.end(), 0u);
        for (size_t c = 0; c < corner_count; ++c)
            ++out.start[size_t(vertex_of_corner[c]) + 1];
        for (size_t v = 0; v < vertex_count; ++v)
            out.start[v + 1] += out.start[v];
        ScratchVector<uint32_t> at(out.start.begin(), out.start.end() - 1);
        for (size_t c = 0; c < corner_count; ++c)
            out.list[at[size_t(vertex_of_corner[c])]++] = uint32_t(c);
        return out;
    }
    // Counted and filled from every thread, then each fan sorted back into the corners' order: a fan is
    // a handful of corners, and the order is what the callers' sums depend on.
    ScratchVector<std::atomic<uint32_t>> fill(vertex_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, vertex_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            fill[v].store(0, std::memory_order_relaxed);
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, corner_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            fill[size_t(vertex_of_corner[c])].fetch_add(1, std::memory_order_relaxed);
    });
    // The starts, as a prefix sum over chunks of vertices: each chunk's total, then each chunk from
    // where the ones before it end.
    const size_t          chunks = (vertex_count + CHUNK - 1) / CHUNK;
    std::vector<uint32_t> chunk_start(chunks + 1, 0);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t ch = r.begin(); ch < r.end(); ++ch) {
            uint32_t k = 0;
            for (size_t v = ch * CHUNK, e = std::min(vertex_count, v + CHUNK); v < e; ++v)
                k += fill[v].load(std::memory_order_relaxed);
            chunk_start[ch + 1] = k;
        }
    });
    for (size_t ch = 0; ch < chunks; ++ch)
        chunk_start[ch + 1] += chunk_start[ch];
    tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks, 1), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t ch = r.begin(); ch < r.end(); ++ch) {
            uint32_t at = chunk_start[ch];
            for (size_t v = ch * CHUNK, e = std::min(vertex_count, v + CHUNK); v < e; ++v) {
                out.start[v] = at;
                at += fill[v].load(std::memory_order_relaxed);
                fill[v].store(out.start[v], std::memory_order_relaxed);
            }
        }
    });
    out.start[vertex_count] = chunk_start[chunks];
    tbb::parallel_for(tbb::blocked_range<size_t>(0, corner_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t c = r.begin(); c < r.end(); ++c)
            out.list[fill[size_t(vertex_of_corner[c])].fetch_add(1, std::memory_order_relaxed)] = uint32_t(c);
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, vertex_count), [&](const tbb::blocked_range<size_t> &r) {
        for (size_t v = r.begin(); v < r.end(); ++v)
            std::sort(out.list.begin() + out.start[v], out.list.begin() + out.start[v + 1]);
    });
    return out;
}

} // namespace TextureBake
} // namespace Slic3r
