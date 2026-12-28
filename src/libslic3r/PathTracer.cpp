#include "PathTracer.hpp"
#include "Point.hpp"
#include "TriangleMesh.hpp"

#include <admesh/stl.h>
#include <Eigen/Core>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>

#include <tbb/blocked_range.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_invoke.h>
#include <tbb/parallel_reduce.h>
#include <tbb/task_arena.h>

namespace Slic3r {
namespace {

// Primitives a leaf holds at most. A bead test costs several triangle tests, so beads take a leaf
// each: the deeper tree culls more of them than its extra boxes cost.
constexpr size_t leaf_triangle_count = 4;
constexpr size_t leaf_bead_count = 1;
// Stays below pathtrace.comp's 32-entry s_blas_stack while preventing deep multi-million-bead BVHs from capping wide leaves.
constexpr int max_bvh_depth = 30;
constexpr size_t sah_bin_count = 12;

struct Bounds
{
    Vec3f min{Vec3f::Constant(std::numeric_limits<float>::max())};
    Vec3f max{Vec3f::Constant(std::numeric_limits<float>::lowest())};

    void include(const Vec3f& point)
    {
        min = min.cwiseMin(point);
        max = max.cwiseMax(point);
    }

    void include(const Bounds& other)
    {
        min = min.cwiseMin(other.min);
        max = max.cwiseMax(other.max);
    }

    float half_area() const
    {
        const Vec3f d = (max - min).cwiseMax(0.0f);
        return d.x() * d.y() + d.y() * d.z() + d.z() * d.x();
    }
};

struct PrimInfo
{
    Bounds bounds;
    Vec3f centroid{Vec3f::Zero()};
    uint32_t index{0};
};

// Parallel binned SAH BVH over primitive bounds and centroids, packed in breadth-first order for the GPU path tracer.
class BvhBuilder
{
public:
    BvhBuilder(std::vector<PrimInfo> prims, size_t leaf_size, const std::atomic<bool>* cancel_token = nullptr)
        : m_prims(std::move(prims)), m_leaf_size(leaf_size), m_cancel_token(cancel_token)
    {
        if (cancelled() || m_prims.empty())
            return;
        const size_t n = m_prims.size();
        const auto [root_bounds, root_centroids] = compute_root_bounds(n);

        // Pre-allocate enough node storage for 2*n - 1 real nodes plus per-thread block tail slack.
        const size_t max_threads = (n > 2048)
            ? std::max<size_t>(1, size_t(tbb::this_task_arena::max_concurrency()))
            : 1;
        const size_t slack = (max_threads * 2 + 4) * size_t(node_block_size);
        m_nodes.resize(2 * n + slack);
        m_node_count.store(1, std::memory_order_relaxed);
        if (n >= parallel_partition_threshold)
            m_scratch.resize(n);

        NodeBlock root_block;
        build_node(0, 0, n, 0, root_bounds, root_centroids, false, root_block);

        m_scratch.clear();
        m_scratch.shrink_to_fit();
        const size_t total_nodes = std::min<size_t>(m_node_count.load(std::memory_order_relaxed), m_nodes.size());
        m_nodes.resize(total_nodes);
    }

    bool cancelled() const { return m_cancel_token != nullptr && m_cancel_token->load(std::memory_order_relaxed); }
    bool empty() const { return m_nodes.empty(); }
    // Primitive entries sorted in leaf order; PrimInfo::index maps each slot back to the source array.
    const std::vector<PrimInfo>& prims() const { return m_prims; }

    // Nodes flattened breadth first so that the children of each inner node remain contiguous and even-aligned.
    std::vector<PathTraceGpuNode> pack_nodes() const
    {
        if (m_nodes.empty())
            return {};
        if (m_nodes[0].is_leaf())
            return {m_nodes[0]};
        // A binary tree over N primitives has at most 2*N - 1 real nodes (+1 alignment pad at slot 1).
        // Unused tail slots from thread-local block allocations are never reachable and are compacted out here.
        std::vector<PathTraceGpuNode> packed(std::min<size_t>(m_nodes.size() + 1, 2 * m_prims.size()));

        if (m_prims.size() <= 2048) {
            std::vector<int> new_indices(m_nodes.size(), -1);
            std::vector<int> queue;
            queue.reserve(packed.size());

            new_indices[0] = 0;
            queue.push_back(0);
            // Slot 1 stays zero-initialized alignment padding so every child pair lands on an even index.
            size_t next_child_idx = 2;
            size_t head = 0;

            while (head < queue.size()) {
                const int u = queue[head++];
                const PathTraceGpuNode& source = m_nodes[size_t(u)];
                const int dst_idx = new_indices[size_t(u)];
                assert(dst_idx >= 0 && dst_idx < int(packed.size()));
                PathTraceGpuNode& dst = packed[size_t(dst_idx)];
                dst = source;

                if (!source.is_leaf()) {
                    const int left_child_dst = int(next_child_idx);
                    const int right_child_dst = int(next_child_idx + 1);
                    next_child_idx += 2;
                    dst.left_or_first = left_child_dst;

                    const int left_src = source.left_or_first;
                    const int right_src = left_src + 1;
                    if (left_src >= 0 && size_t(left_src) < m_nodes.size()) {
                        new_indices[size_t(left_src)] = left_child_dst;
                        queue.push_back(left_src);
                    }
                    if (right_src >= 0 && size_t(right_src) < m_nodes.size()) {
                        new_indices[size_t(right_src)] = right_child_dst;
                        queue.push_back(right_src);
                    }
                }
            }

            packed.resize(next_child_idx);
            if (packed.capacity() > packed.size() + 1024)
                packed.shrink_to_fit();
            return packed;
        }

        // Parallel Top-Level BFS followed by slab-parallel subtree BFS: preserves contiguous even child pairs.
        struct NodeRef
        {
            int src;
            int dst;
        };
        constexpr int TOP_BFS_DEPTH = 10;
        std::vector<NodeRef> top_queue;
        top_queue.reserve(size_t(1) << TOP_BFS_DEPTH);
        top_queue.push_back({0, 0});
        // Slot 1 stays zero-initialized alignment padding so every child pair lands on an even index.
        size_t next_child_idx = 2;
        size_t head = 0;

        for (int depth = 0; depth < TOP_BFS_DEPTH && head < top_queue.size(); ++depth) {
            const size_t level_end = top_queue.size();
            while (head < level_end) {
                const NodeRef ref = top_queue[head++];
                const PathTraceGpuNode& source = m_nodes[size_t(ref.src)];
                assert(ref.dst >= 0 && ref.dst < int(packed.size()));
                PathTraceGpuNode& dst = packed[size_t(ref.dst)];
                dst = source;

                if (!source.is_leaf()) {
                    const int left_child_dst = int(next_child_idx);
                    const int right_child_dst = int(next_child_idx + 1);
                    next_child_idx += 2;
                    dst.left_or_first = left_child_dst;

                    const int left_src = source.left_or_first;
                    const int right_src = left_src + 1;
                    if (left_src >= 0 && size_t(left_src) < m_nodes.size())
                        top_queue.push_back({left_src, left_child_dst});
                    if (right_src >= 0 && size_t(right_src) < m_nodes.size())
                        top_queue.push_back({right_src, right_child_dst});
                }
            }
        }

        if (head >= top_queue.size()) {
            packed.resize(next_child_idx);
            return packed;
        }

        const size_t num_roots = top_queue.size() - head;
        std::vector<size_t> desc_counts(num_roots, 0);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_roots, 8),
            [&](const tbb::blocked_range<size_t>& r) {
                std::vector<int> stack;
                stack.reserve(64);
                for (size_t i = r.begin(); i < r.end(); ++i) {
                    size_t count = 0;
                    stack.clear();
                    stack.push_back(top_queue[head + i].src);
                    while (!stack.empty()) {
                        const int u = stack.back();
                        stack.pop_back();
                        const PathTraceGpuNode& src = m_nodes[size_t(u)];
                        if (!src.is_leaf()) {
                            count += 2;
                            const int left_src = src.left_or_first;
                            const int right_src = left_src + 1;
                            if (left_src >= 0 && size_t(left_src) < m_nodes.size())
                                stack.push_back(left_src);
                            if (right_src >= 0 && size_t(right_src) < m_nodes.size())
                                stack.push_back(right_src);
                        }
                    }
                    desc_counts[i] = count;
                }
            });

        std::vector<size_t> slab_base(num_roots, 0);
        size_t total_size = next_child_idx;
        for (size_t i = 0; i < num_roots; ++i) {
            slab_base[i] = total_size;
            total_size += desc_counts[i];
        }
        assert(total_size <= packed.size());

        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_roots, 1),
            [&](const tbb::blocked_range<size_t>& r) {
                std::vector<NodeRef> local_queue;
                for (size_t i = r.begin(); i < r.end(); ++i) {
                    local_queue.clear();
                    local_queue.reserve(desc_counts[i] + 1);
                    local_queue.push_back(top_queue[head + i]);
                    size_t local_next = slab_base[i];
                    size_t local_head = 0;
                    while (local_head < local_queue.size()) {
                        const NodeRef ref = local_queue[local_head++];
                        const PathTraceGpuNode& source = m_nodes[size_t(ref.src)];
                        assert(ref.dst >= 0 && ref.dst < int(packed.size()));
                        PathTraceGpuNode& dst = packed[size_t(ref.dst)];
                        dst = source;

                        if (!source.is_leaf()) {
                            const int left_child_dst = int(local_next);
                            const int right_child_dst = int(local_next + 1);
                            local_next += 2;
                            dst.left_or_first = left_child_dst;

                            const int left_src = source.left_or_first;
                            const int right_src = left_src + 1;
                            if (left_src >= 0 && size_t(left_src) < m_nodes.size())
                                local_queue.push_back({left_src, left_child_dst});
                            if (right_src >= 0 && size_t(right_src) < m_nodes.size())
                                local_queue.push_back({right_src, right_child_dst});
                        }
                    }
                    assert(local_next == slab_base[i] + desc_counts[i]);
                }
            });

        packed.resize(total_size);
        if (packed.capacity() > packed.size() + 4096)
            packed.shrink_to_fit();
        return packed;
    }

private:
    static constexpr size_t parallel_bin_threshold = 32768;
    static constexpr size_t parallel_partition_threshold = 65536;
    static constexpr size_t partition_chunk_size = 16384;
    static constexpr size_t exact_sah_max_count = 16;
    static constexpr size_t max_sah_leaf_size = 8;
    static constexpr float sah_traversal_cost = 1.25f;
    static constexpr float sah_intersect_cost = 1.0f;
    static constexpr uint32_t node_block_size = 128;

    struct NodeBlock
    {
        uint32_t next{0};
        uint32_t end{0};
    };

    uint32_t alloc_node_pair(NodeBlock& block)
    {
        if (block.next + 2 > block.end) {
            const uint32_t base = m_node_count.fetch_add(node_block_size, std::memory_order_relaxed);
            block.next = base;
            block.end = std::min<uint32_t>(base + node_block_size, uint32_t(m_nodes.size()));
        }
        const uint32_t left = block.next;
        block.next += 2;
        return left;
    }

    void make_leaf(uint32_t node_index, size_t first, size_t count, const Bounds& node_bounds)
    {
        PathTraceGpuNode& node = m_nodes[node_index];
        for (size_t axis = 0; axis < 3; ++axis) {
            node.bounds_min[axis] = node_bounds.min[axis];
            node.bounds_max[axis] = node_bounds.max[axis];
        }
        node.left_or_first = int32_t(first);
        node.count_and_axis = uint32_t(count) & 0x3FFFFFFFu;
    }

    struct Bin
    {
        Bounds bounds;
        size_t count{0};
    };

    using AxisBins = std::array<std::array<Bin, sah_bin_count>, 3>;

    std::pair<Bounds, Bounds> compute_root_bounds(size_t n) const
    {
        if (n < parallel_bin_threshold) {
            Bounds root_bounds;
            Bounds root_centroids;
            for (const PrimInfo& p : m_prims) {
                root_bounds.include(p.bounds);
                root_centroids.include(p.centroid);
            }
            return {root_bounds, root_centroids};
        }
        struct RootAccum
        {
            Bounds bounds;
            Bounds centroids;
        };
        const RootAccum root = tbb::parallel_reduce(
            tbb::blocked_range<size_t>(0, n, 8192),
            RootAccum{},
            [&](const tbb::blocked_range<size_t>& r, RootAccum init) {
                for (size_t i = r.begin(); i < r.end(); ++i) {
                    init.bounds.include(m_prims[i].bounds);
                    init.centroids.include(m_prims[i].centroid);
                }
                return init;
            },
            [](const RootAccum& a, const RootAccum& b) {
                RootAccum out = a;
                out.bounds.include(b.bounds);
                out.centroids.include(b.centroids);
                return out;
            });
        return {root.bounds, root.centroids};
    }

    static void find_best_sah_split(const PrimInfo* src, size_t first, size_t count, const Bounds& centroid_bounds,
                                    const Vec3f& extent, int& best_axis, size_t& best_split_bin)
    {
        std::array<float, 3> scale{0.0f, 0.0f, 0.0f};
        std::array<float, 3> min_c{0.0f, 0.0f, 0.0f};
        std::array<int, 3> valid_axes{};
        int num_valid = 0;
        for (int a = 0; a < 3; ++a) {
            if (extent[a] > 1e-5f) {
                scale[size_t(a)] = float(sah_bin_count) / extent[a];
                min_c[size_t(a)] = centroid_bounds.min[a];
                valid_axes[size_t(num_valid++)] = a;
            }
        }
        if (num_valid == 0)
            return;

        const auto accum_range = [&](size_t begin, size_t end, AxisBins& out) {
            for (size_t i = begin; i < end; ++i) {
                const Vec3f& c = src[i].centroid;
                const Bounds& b = src[i].bounds;
                for (int k = 0; k < num_valid; ++k) {
                    const size_t a = size_t(valid_axes[size_t(k)]);
                    const int bin_idx = std::clamp(int((c[Eigen::Index(a)] - min_c[a]) * scale[a]), 0, int(sah_bin_count) - 1);
                    Bin& dst_bin = out[a][size_t(bin_idx)];
                    ++dst_bin.count;
                    dst_bin.bounds.include(b);
                }
            }
        };

        AxisBins axis_bins{};
        if (count >= parallel_bin_threshold) {
            tbb::enumerable_thread_specific<AxisBins> tls_bins;
            tbb::parallel_for(tbb::blocked_range<size_t>(first, first + count, 8192),
                [&](const tbb::blocked_range<size_t>& r) {
                    AxisBins& local_bins = tls_bins.local();
                    accum_range(r.begin(), r.end(), local_bins);
                });
            for (const AxisBins& local : tls_bins) {
                for (int k = 0; k < num_valid; ++k) {
                    const size_t a = size_t(valid_axes[size_t(k)]);
                    for (size_t b = 0; b < sah_bin_count; ++b) {
                        if (local[a][b].count > 0) {
                            axis_bins[a][b].count += local[a][b].count;
                            axis_bins[a][b].bounds.include(local[a][b].bounds);
                        }
                    }
                }
            }
        } else {
            accum_range(first, first + count, axis_bins);
        }

        float best_cost = std::numeric_limits<float>::max();
        for (int k = 0; k < num_valid; ++k) {
            const int axis = valid_axes[size_t(k)];
            const auto& bins = axis_bins[size_t(axis)];

            std::array<float, sah_bin_count - 1> left_area{};
            std::array<size_t, sah_bin_count - 1> left_count{};
            Bounds cur_left;
            size_t cur_left_cnt = 0;
            for (size_t b = 0; b + 1 < sah_bin_count; ++b) {
                if (bins[b].count > 0) {
                    cur_left.include(bins[b].bounds);
                    cur_left_cnt += bins[b].count;
                }
                left_area[b] = cur_left_cnt > 0 ? cur_left.half_area() : 0.0f;
                left_count[b] = cur_left_cnt;
            }

            Bounds cur_right;
            size_t cur_right_cnt = 0;
            for (size_t s = sah_bin_count - 1; s >= 1; --s) {
                if (bins[s].count > 0) {
                    cur_right.include(bins[s].bounds);
                    cur_right_cnt += bins[s].count;
                }
                if (left_count[s - 1] == 0 || cur_right_cnt == 0)
                    continue;
                const float cost = left_area[s - 1] * float(left_count[s - 1]) + cur_right.half_area() * float(cur_right_cnt);
                if (cost < best_cost) {
                    best_cost = cost;
                    best_axis = axis;
                    best_split_bin = s;
                }
            }
        }
    }

    bool partition_parallel(size_t first, size_t count, int best_axis, size_t best_split_bin,
                            float scale, float min_c, bool in_scratch, size_t& middle,
                            Bounds& left_bounds, Bounds& left_centroids,
                            Bounds& right_bounds, Bounds& right_centroids)
    {
        const PrimInfo* par_src = (in_scratch ? m_scratch.data() : m_prims.data()) + first;
        PrimInfo* par_dst = (in_scratch ? m_prims.data() : m_scratch.data()) + first;
        const size_t num_chunks = (count + partition_chunk_size - 1) / partition_chunk_size;
        struct ChunkMeta
        {
            size_t left_count{0};
            Bounds left_bounds;
            Bounds left_centroids;
            Bounds right_bounds;
            Bounds right_centroids;
        };
        std::vector<ChunkMeta> chunks(num_chunks);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_chunks, 1),
            [&](const tbb::blocked_range<size_t>& r) {
                for (size_t c = r.begin(); c < r.end(); ++c) {
                    const size_t c_begin = c * partition_chunk_size;
                    const size_t c_end = std::min(c_begin + partition_chunk_size, count);
                    ChunkMeta meta;
                    for (size_t i = c_begin; i < c_end; ++i) {
                        const PrimInfo& p = par_src[i];
                        const int b = std::clamp(int((p.centroid[best_axis] - min_c) * scale), 0, int(sah_bin_count) - 1);
                        if (size_t(b) < best_split_bin) {
                            ++meta.left_count;
                            meta.left_bounds.include(p.bounds);
                            meta.left_centroids.include(p.centroid);
                        } else {
                            meta.right_bounds.include(p.bounds);
                            meta.right_centroids.include(p.centroid);
                        }
                    }
                    chunks[c] = meta;
                }
            });

        size_t total_left = 0;
        for (const ChunkMeta& m : chunks)
            total_left += m.left_count;
        if (total_left == 0 || total_left == count)
            return false;

        std::vector<size_t> left_offsets(num_chunks);
        std::vector<size_t> right_offsets(num_chunks);
        size_t l_off = 0;
        size_t r_off = total_left;
        for (size_t c = 0; c < num_chunks; ++c) {
            const size_t c_begin = c * partition_chunk_size;
            const size_t c_end = std::min(c_begin + partition_chunk_size, count);
            const ChunkMeta& m = chunks[c];
            left_offsets[c] = l_off;
            right_offsets[c] = r_off;
            l_off += m.left_count;
            r_off += (c_end - c_begin) - m.left_count;
            left_bounds.include(m.left_bounds);
            left_centroids.include(m.left_centroids);
            right_bounds.include(m.right_bounds);
            right_centroids.include(m.right_centroids);
        }

        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_chunks, 1),
            [&](const tbb::blocked_range<size_t>& r) {
                for (size_t c = r.begin(); c < r.end(); ++c) {
                    const size_t c_begin = c * partition_chunk_size;
                    const size_t c_end = std::min(c_begin + partition_chunk_size, count);
                    size_t l_pos = left_offsets[c];
                    size_t r_pos = right_offsets[c];
                    for (size_t i = c_begin; i < c_end; ++i) {
                        const PrimInfo& p = par_src[i];
                        const int b = std::clamp(int((p.centroid[best_axis] - min_c) * scale), 0, int(sah_bin_count) - 1);
                        if (size_t(b) < best_split_bin)
                            par_dst[l_pos++] = p;
                        else
                            par_dst[r_pos++] = p;
                    }
                }
            });
        middle = first + total_left;
        return true;
    }

    bool partition_in_place(size_t first, size_t count, int best_axis, size_t best_split_bin,
                            float scale, float min_c, size_t& middle,
                            Bounds& left_bounds, Bounds& left_centroids,
                            Bounds& right_bounds, Bounds& right_centroids)
    {
        size_t lo = first;
        size_t hi = first + count;
        while (lo < hi) {
            const PrimInfo& p = m_prims[lo];
            const int b = std::clamp(int((p.centroid[best_axis] - min_c) * scale), 0, int(sah_bin_count) - 1);
            if (size_t(b) < best_split_bin) {
                left_bounds.include(p.bounds);
                left_centroids.include(p.centroid);
                ++lo;
            } else {
                --hi;
                std::swap(m_prims[lo], m_prims[hi]);
                const PrimInfo& rp = m_prims[hi];
                right_bounds.include(rp.bounds);
                right_centroids.include(rp.centroid);
            }
        }
        if (lo == first || lo == first + count)
            return false;
        middle = lo;
        return true;
    }

    void build_node(uint32_t node_index, size_t first, size_t count, int depth,
                    const Bounds& node_bounds, const Bounds& centroid_bounds, bool in_scratch,
                    NodeBlock& local_block)
    {
        if (node_index >= m_nodes.size())
            return;
        if ((depth & 3) == 0 && cancelled())
            return;

        // Every leaf must end up in m_prims so pack_path_trace_scene reads one contiguous permutation.
        if (in_scratch && (count <= m_leaf_size || depth >= max_bvh_depth || count < parallel_partition_threshold)) {
            std::copy_n(m_scratch.begin() + first, count, m_prims.begin() + first);
            in_scratch = false;
        }

        if (count <= m_leaf_size || depth >= max_bvh_depth) {
            make_leaf(node_index, first, count, node_bounds);
            return;
        }

        const Vec3f extent = centroid_bounds.max - centroid_bounds.min;
        int best_axis = -1;
        size_t middle = first + count / 2;
        Bounds left_bounds, left_centroids, right_bounds, right_centroids;
        bool child_in_scratch = in_scratch;

        if (count <= exact_sah_max_count) {
            // Zero-allocation stack-local exact 3-axis SAH sweep for small nodes (2 <= count <= 16).
            std::array<uint8_t, exact_sah_max_count> order{};
            std::array<uint8_t, exact_sah_max_count> best_order{};
            std::array<float, exact_sah_max_count> keys{};
            std::array<float, exact_sah_max_count> right_area{};
            float best_cost = std::numeric_limits<float>::max();
            size_t best_split = 0;

            for (int axis = 0; axis < 3; ++axis) {
                if (extent[axis] <= 1e-6f)
                    continue;
                for (size_t i = 0; i < count; ++i) {
                    order[i] = uint8_t(i);
                    keys[i] = m_prims[first + i].centroid[axis];
                }
                for (size_t i = 1; i < count; ++i) {
                    const uint8_t idx = order[i];
                    const float key = keys[idx];
                    size_t j = i;
                    while (j > 0 && keys[order[j - 1]] > key) {
                        order[j] = order[j - 1];
                        --j;
                    }
                    order[j] = idx;
                }

                Bounds suffix_bounds;
                for (size_t s = count - 1; s >= 1; --s) {
                    suffix_bounds.include(m_prims[first + order[s]].bounds);
                    right_area[s] = suffix_bounds.half_area();
                }

                Bounds prefix_bounds;
                for (size_t s = 1; s < count; ++s) {
                    prefix_bounds.include(m_prims[first + order[s - 1]].bounds);
                    const float cost = prefix_bounds.half_area() * float(s) + right_area[s] * float(count - s);
                    if (cost < best_cost) {
                        best_cost = cost;
                        best_axis = axis;
                        best_split = s;
                        best_order = order;
                    }
                }
            }

            // For triangle BVHs (leaf_size > 1), allow SAH split-vs-leaf termination up to 8 triangles
            // when splitting does not reduce SAH cost. Beads always keep leaf_bead_count == 1.
            if (m_leaf_size > 1 && count <= max_sah_leaf_size) {
                const float parent_area = node_bounds.half_area();
                if (best_axis < 0 ||
                    (parent_area > 0.0f &&
                     sah_traversal_cost * parent_area + sah_intersect_cost * best_cost >= sah_intersect_cost * parent_area * float(count))) {
                    make_leaf(node_index, first, count, node_bounds);
                    return;
                }
            }

            if (best_axis >= 0) {
                std::array<PrimInfo, exact_sah_max_count> tmp;
                for (size_t i = 0; i < count; ++i)
                    tmp[i] = m_prims[first + best_order[i]];
                for (size_t i = 0; i < count; ++i)
                    m_prims[first + i] = tmp[i];
                middle = first + best_split;
                for (size_t i = first; i < middle; ++i) {
                    left_bounds.include(m_prims[i].bounds);
                    left_centroids.include(m_prims[i].centroid);
                }
                for (size_t i = middle; i < first + count; ++i) {
                    right_bounds.include(m_prims[i].bounds);
                    right_centroids.include(m_prims[i].centroid);
                }
                child_in_scratch = false;
            }
        } else {
            size_t best_split_bin = 0;
            const PrimInfo* src = in_scratch ? m_scratch.data() : m_prims.data();
            find_best_sah_split(src, first, count, centroid_bounds, extent, best_axis, best_split_bin);

            if (best_axis >= 0) {
                const float scale = float(sah_bin_count) / extent[best_axis];
                const float min_c = centroid_bounds.min[best_axis];
                if (count >= parallel_partition_threshold) {
                    if (partition_parallel(first, count, best_axis, best_split_bin, scale, min_c, in_scratch,
                                           middle, left_bounds, left_centroids, right_bounds, right_centroids))
                        child_in_scratch = !in_scratch;
                    else
                        best_axis = -1;
                } else {
                    if (partition_in_place(first, count, best_axis, best_split_bin, scale, min_c,
                                           middle, left_bounds, left_centroids, right_bounds, right_centroids))
                        child_in_scratch = false;
                    else
                        best_axis = -1;
                }
            }
        }

        if (best_axis < 0) {
            if (in_scratch) {
                std::copy_n(m_scratch.begin() + first, count, m_prims.begin() + first);
                in_scratch = false;
            }
            Eigen::Index axis = 0;
            extent.maxCoeff(&axis);
            best_axis = int(axis);
            middle = first + count / 2;
            std::nth_element(m_prims.begin() + first, m_prims.begin() + middle, m_prims.begin() + first + count,
                [&](const PrimInfo& lhs, const PrimInfo& rhs) {
                    return lhs.centroid[axis] < rhs.centroid[axis];
                });
            left_bounds = Bounds{};
            left_centroids = Bounds{};
            right_bounds = Bounds{};
            right_centroids = Bounds{};
            for (size_t i = first; i < middle; ++i) {
                left_bounds.include(m_prims[i].bounds);
                left_centroids.include(m_prims[i].centroid);
            }
            for (size_t i = middle; i < first + count; ++i) {
                right_bounds.include(m_prims[i].bounds);
                right_centroids.include(m_prims[i].centroid);
            }
            child_in_scratch = false;
        }

        if (cancelled())
            return;

        const uint32_t left_node = alloc_node_pair(local_block);
        const uint32_t right_node = left_node + 1;

        PathTraceGpuNode& node = m_nodes[node_index];
        for (size_t axis = 0; axis < 3; ++axis) {
            node.bounds_min[axis] = node_bounds.min[axis];
            node.bounds_max[axis] = node_bounds.max[axis];
        }
        node.left_or_first = int32_t(left_node);
        node.count_and_axis = (uint32_t(std::clamp(best_axis, 0, 2)) << 30);

        if (count > 2048) {
            tbb::parallel_invoke(
                [&] { build_node(left_node, first, middle - first, depth + 1, left_bounds, left_centroids, child_in_scratch, m_node_blocks.local()); },
                [&] { build_node(right_node, middle, first + count - middle, depth + 1, right_bounds, right_centroids, child_in_scratch, m_node_blocks.local()); }
            );
        } else {
            build_node(left_node, first, middle - first, depth + 1, left_bounds, left_centroids, child_in_scratch, local_block);
            build_node(right_node, middle, first + count - middle, depth + 1, right_bounds, right_centroids, child_in_scratch, local_block);
        }
    }

    std::vector<PrimInfo> m_prims;
    std::vector<PrimInfo> m_scratch;
    std::vector<PathTraceGpuNode> m_nodes;
    std::atomic<uint32_t> m_node_count{0};
    tbb::enumerable_thread_specific<NodeBlock> m_node_blocks;
    size_t m_leaf_size;
    const std::atomic<bool>* m_cancel_token{nullptr};
};

} // namespace

uint32_t pack_unit_vector_oct(const Vec3f& n)
{
    const float l1 = std::abs(n.x()) + std::abs(n.y()) + std::abs(n.z());
    if (!(l1 > 0.0f))
        return pack_unit_vector_oct(Vec3f::UnitZ());
    float x = n.x() / l1;
    float y = n.y() / l1;
    if (n.z() < 0.0f) {
        const float fx = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        const float fy = (1.0f - std::abs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = fx;
        y = fy;
    }
    const auto snorm16 = [](float v) {
        return uint32_t(uint16_t(int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f))));
    };
    return snorm16(x) | (snorm16(y) << 16);
}

Vec3f unpack_unit_vector_oct(uint32_t packed)
{
    const auto snorm = [](uint32_t bits) { return std::clamp(float(int16_t(uint16_t(bits))) / 32767.0f, -1.0f, 1.0f); };
    Vec3f n{snorm(packed & 0xFFFFu), snorm(packed >> 16), 0.0f};
    n.z() = 1.0f - std::abs(n.x()) - std::abs(n.y());
    const float t = std::max(-n.z(), 0.0f);
    n.x() += n.x() >= 0.0f ? -t : t;
    n.y() += n.y() >= 0.0f ? -t : t;
    return n.normalized();
}

void append_path_trace_triangles(std::vector<PathTraceTriangle>& triangles,
                                 const indexed_triangle_set& its,
                                 const Vec4f& albedo,
                                 bool smooth_normals)
{
    if (its.indices.empty() || its.vertices.empty())
        return;
    const Vec4f clamped_albedo = albedo.cwiseMax(0.0f).cwiseMin(1.0f);

    const size_t base = triangles.size();
    const size_t needed = base + its.indices.size();
    if (needed > triangles.capacity())
        triangles.reserve(std::max(needed, triangles.capacity() * 2));
    triangles.resize(needed);

    const auto parallel_fill = [&](auto fn) {
        if (its.indices.size() >= 8192) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, its.indices.size()),
                [&](const tbb::blocked_range<size_t>& range) {
                    for (size_t f = range.begin(); f < range.end(); ++f)
                        fn(f);
                });
        } else {
            for (size_t f = 0; f < its.indices.size(); ++f)
                fn(f);
        }
    };

    if (!smooth_normals) {
        parallel_fill([&](size_t f) {
            const Vec3i32& face = its.indices[f];
            PathTraceTriangle& triangle = triangles[base + f];
            triangle.a = its.vertices[size_t(face.x())];
            triangle.b = its.vertices[size_t(face.y())];
            triangle.c = its.vertices[size_t(face.z())];
            triangle.albedo = clamped_albedo;
            triangle.smooth = false;
        });
        return;
    }

    // Match GLModel::init_from(): 5.0 degree crease threshold + 0.001 mm thin-sliver alignment.
    const std::vector<Vec3f> corner_normals = its_smooth_corner_normals(its, 5.0, 0.001);
    parallel_fill([&](size_t f) {
        const Vec3i32& face = its.indices[f];
        PathTraceTriangle& triangle = triangles[base + f];
        triangle.a = its.vertices[size_t(face.x())];
        triangle.b = its.vertices[size_t(face.y())];
        triangle.c = its.vertices[size_t(face.z())];
        triangle.albedo = clamped_albedo;
        bool has_valid_normal = false;
        for (size_t k = 0; k < 3; ++k) {
            const Vec3f& cn = corner_normals[3 * f + k];
            if (cn.squaredNorm() > 0.0f) {
                triangle.vertex_normals[k] = pack_unit_vector_oct(cn);
                has_valid_normal = true;
            } else {
                triangle.vertex_normals[k] = pack_unit_vector_oct(Vec3f::UnitZ());
            }
        }
        triangle.smooth = has_valid_normal;
    });
}

void append_path_trace_triangles(std::vector<PathTraceTriangle>& triangles,
                                 const std::vector<Vec3f>& vertices,
                                 const std::vector<Vec3i32>& indices,
                                 const Vec4f& albedo,
                                 bool smooth_normals)
{
    if (indices.empty() || vertices.empty())
        return;
    if (!smooth_normals) {
        const Vec4f clamped_albedo = albedo.cwiseMax(0.0f).cwiseMin(1.0f);
        const size_t base = triangles.size();
        const size_t needed = base + indices.size();
        if (needed > triangles.capacity())
            triangles.reserve(std::max(needed, triangles.capacity() * 2));
        triangles.resize(needed);
        if (indices.size() >= 8192) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, indices.size()),
                [&](const tbb::blocked_range<size_t>& range) {
                    for (size_t f = range.begin(); f < range.end(); ++f) {
                        const Vec3i32& face = indices[f];
                        PathTraceTriangle& triangle = triangles[base + f];
                        triangle.a = vertices[size_t(face.x())];
                        triangle.b = vertices[size_t(face.y())];
                        triangle.c = vertices[size_t(face.z())];
                        triangle.albedo = clamped_albedo;
                        triangle.smooth = false;
                    }
                });
        } else {
            for (size_t f = 0; f < indices.size(); ++f) {
                const Vec3i32& face = indices[f];
                PathTraceTriangle& triangle = triangles[base + f];
                triangle.a = vertices[size_t(face.x())];
                triangle.b = vertices[size_t(face.y())];
                triangle.c = vertices[size_t(face.z())];
                triangle.albedo = clamped_albedo;
                triangle.smooth = false;
            }
        }
        return;
    }
    indexed_triangle_set its;
    its.vertices = vertices;
    its.indices = indices;
    append_path_trace_triangles(triangles, its, albedo, true);
}

void append_path_trace_triangles(std::vector<PathTraceTriangle>& triangles,
                                 const std::vector<Vec3f>& vertices,
                                 const std::vector<Vec3i32>& indices,
                                 const Vec3f& albedo,
                                 bool smooth_normals)
{
    append_path_trace_triangles(triangles, vertices, indices, Vec4f(albedo.x(), albedo.y(), albedo.z(), 1.0f), smooth_normals);
}

namespace {

float invalid_vertex_id_bits()
{
    float bits;
    const uint32_t invalid_v_id = UINT32_MAX;
    std::memcpy(&bits, &invalid_v_id, sizeof(float));
    return bits;
}

// Packs the primitives in the order of the BVH leaves; fetch(prim_idx) returns {source, orig_idx}
// and pack(source, slot) fills a slot's geometry.
template<typename Fetch, typename Pack>
PathTraceGpuScene pack_path_trace_scene(const BvhBuilder& bvh, Fetch fetch, Pack pack, bool with_shadings = true)
{
    if (bvh.cancelled() || bvh.empty())
        return {};
    const std::vector<PrimInfo>& prims = bvh.prims();
    PathTraceGpuScene packed;
    packed.triangles.resize(prims.size());
    if (with_shadings)
        packed.shadings.resize(prims.size());
    packed.original_indices.resize(prims.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, prims.size()),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t i = range.begin(); i < range.end(); ++i) {
                const auto [source, orig_idx] = fetch(prims[i].index);
                packed.original_indices[i] = orig_idx;
                PathTraceGpuTriangle& slot = packed.triangles[i];
                if (with_shadings) {
                    PathTraceGpuShading& shading = packed.shadings[i];
                    for (Eigen::Index channel = 0; channel < 4; ++channel)
                        shading.albedo[size_t(channel)] = source.albedo[channel];
                    shading.params = {0.20f, 0.0f, 0.0f, 0.0f};
                }
                pack(source, slot);
                slot.a[3] = -1.0f; // default tag_z
                slot.b[3] = invalid_vertex_id_bits();
                slot.c[3] = std::clamp(source.albedo[3], 0.0f, 1.0f); // opacity
            }
        });
    packed.nodes = bvh.pack_nodes();
    return packed;
}

constexpr size_t presplit_min_triangles = 32;
constexpr uint8_t presplit_max_depth = 4;
constexpr float presplit_area_ratio = 16.0f;
constexpr float presplit_edge_sq_ratio = 64.0f;

float triangle_longest_edge_sq(const PathTraceTriangle& tri)
{
    const float e01 = (tri.b - tri.a).squaredNorm();
    const float e12 = (tri.c - tri.b).squaredNorm();
    const float e20 = (tri.a - tri.c).squaredNorm();
    return std::max(e01, std::max(e12, e20));
}

uint32_t interpolate_packed_normal(uint32_t n0_packed, uint32_t n1_packed)
{
    const Vec3f n0 = unpack_unit_vector_oct(n0_packed);
    const Vec3f n1 = unpack_unit_vector_oct(n1_packed);
    const Vec3f sum = n0 + n1;
    return pack_unit_vector_oct(sum.squaredNorm() > 1e-12f ? Vec3f(sum.normalized()) : n0);
}

// Disjoint longest-edge midpoint split: replaces one triangle with two non-overlapping
// sub-triangles preserving winding, total area, albedo/opacity, and smooth vertex normals.
std::pair<PathTraceTriangle, PathTraceTriangle> split_triangle_longest_edge(const PathTraceTriangle& tri)
{
    const float e01 = (tri.b - tri.a).squaredNorm();
    const float e12 = (tri.c - tri.b).squaredNorm();
    const float e20 = (tri.a - tri.c).squaredNorm();

    PathTraceTriangle t0 = tri;
    PathTraceTriangle t1 = tri;
    if (e01 >= e12 && e01 >= e20) {
        const Vec3f mid = 0.5f * (tri.a + tri.b);
        t0.b = mid;
        t1.a = mid;
        if (tri.smooth) {
            const uint32_t nm = interpolate_packed_normal(tri.vertex_normals[0], tri.vertex_normals[1]);
            t0.vertex_normals[1] = nm;
            t1.vertex_normals[0] = nm;
        }
    } else if (e12 >= e20) {
        const Vec3f mid = 0.5f * (tri.b + tri.c);
        t0.c = mid;
        t1.b = mid;
        if (tri.smooth) {
            const uint32_t nm = interpolate_packed_normal(tri.vertex_normals[1], tri.vertex_normals[2]);
            t0.vertex_normals[2] = nm;
            t1.vertex_normals[1] = nm;
        }
    } else {
        const Vec3f mid = 0.5f * (tri.c + tri.a);
        t0.c = mid;
        t1.a = mid;
        if (tri.smooth) {
            const uint32_t nm = interpolate_packed_normal(tri.vertex_normals[2], tri.vertex_normals[0]);
            t0.vertex_normals[2] = nm;
            t1.vertex_normals[0] = nm;
        }
    }
    return {t0, t1};
}

// Bounded-budget (+12.5% cap) disjoint pre-splitting of outlier large/diagonal triangles.
// Never creates duplicate primitive references (which would break translucent Prepare shadow sums).
void presplit_outlier_triangles(const std::vector<PathTraceTriangle>& triangles,
                                std::vector<PrimInfo>& prims,
                                std::vector<PathTraceTriangle>& split_storage,
                                std::vector<uint32_t>& split_orig_indices,
                                const std::atomic<bool>* cancel_token)
{
    const size_t n = triangles.size();
    if (n < presplit_min_triangles)
        return;
    if (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
        return;

    constexpr size_t max_samples = 4096;
    const size_t stride = std::max<size_t>(1, n / max_samples);
    std::vector<float> sample_areas;
    std::vector<float> sample_e2;
    sample_areas.reserve(std::min(n, max_samples + 1));
    sample_e2.reserve(std::min(n, max_samples + 1));
    for (size_t i = 0; i < n; i += stride) {
        const float area = prims[i].bounds.half_area();
        const float e2 = triangle_longest_edge_sq(triangles[i]);
        if (area > 0.0f)
            sample_areas.push_back(area);
        if (e2 > 0.0f)
            sample_e2.push_back(e2);
    }
    if (sample_areas.empty() || sample_e2.empty())
        return;

    const size_t area_mid = sample_areas.size() / 2;
    std::nth_element(sample_areas.begin(), sample_areas.begin() + area_mid, sample_areas.end());
    const float area_thresh = std::max(sample_areas[area_mid] * presplit_area_ratio, 1e-4f);

    const size_t e2_mid = sample_e2.size() / 2;
    std::nth_element(sample_e2.begin(), sample_e2.begin() + e2_mid, sample_e2.end());
    const float e2_thresh = std::max(sample_e2[e2_mid] * presplit_edge_sq_ratio, 1e-4f);

    struct Candidate
    {
        float score;
        uint32_t prim_pos;
        uint8_t depth;
    };
    const auto cand_less = [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score)
            return a.score < b.score;
        return a.prim_pos > b.prim_pos;
    };

    const auto eval_outlier_score = [&](const Bounds& b, const PathTraceTriangle& tri) -> float {
        // Keep smooth triangles with varying vertex normals unsplit so linear normal interpolation
        // and Hanika shadow-terminator lift remain 100% invariant across curved/filleted faces.
        if (tri.smooth && (tri.vertex_normals[0] != tri.vertex_normals[1] ||
                           tri.vertex_normals[1] != tri.vertex_normals[2]))
            return 0.0f;
        const float area = b.half_area();
        if (!(area > 1e-6f))
            return 0.0f;
        const float area_ratio = area / area_thresh;
        const float e2_ratio = triangle_longest_edge_sq(tri) / e2_thresh;
        const float score = std::max(area_ratio, e2_ratio);
        return score > 1.0f ? score : 0.0f;
    };

    std::vector<Candidate> heap;
    for (size_t i = 0; i < n; ++i) {
        const Bounds& b = prims[i].bounds;
        if (b.half_area() <= area_thresh && (b.max - b.min).squaredNorm() <= e2_thresh)
            continue;
        const float score = eval_outlier_score(b, triangles[i]);
        if (score > 0.0f)
            heap.push_back({score, uint32_t(i), 0});
    }
    if (heap.empty())
        return;

    std::make_heap(heap.begin(), heap.end(), cand_less);

    const size_t max_extra = std::max<size_t>(1, n / 8);
    prims.reserve(n + max_extra);
    split_storage.reserve(std::min(max_extra * 2, n));
    split_orig_indices.reserve(std::min(max_extra * 2, n));

    const auto make_prim_info = [](const PathTraceTriangle& tri, uint32_t idx) {
        PrimInfo p;
        p.bounds.include(tri.a);
        p.bounds.include(tri.b);
        p.bounds.include(tri.c);
        p.centroid = (tri.a + tri.b + tri.c) * (1.0f / 3.0f);
        p.index = idx;
        return p;
    };

    size_t splits_done = 0;
    while (!heap.empty() && splits_done < max_extra) {
        if ((splits_done & 1023u) == 0u && cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
            return;
        std::pop_heap(heap.begin(), heap.end(), cand_less);
        const Candidate cand = heap.back();
        heap.pop_back();

        const uint32_t cur_idx = prims[cand.prim_pos].index;
        PathTraceTriangle parent;
        uint32_t orig_idx = 0;
        uint32_t slot0 = 0;
        if (cur_idx < uint32_t(n)) {
            orig_idx = cur_idx;
            parent = triangles[orig_idx];
            slot0 = uint32_t(split_storage.size());
            split_storage.emplace_back();
            split_orig_indices.push_back(orig_idx);
        } else {
            slot0 = cur_idx - uint32_t(n);
            orig_idx = split_orig_indices[slot0];
            parent = split_storage[slot0];
        }

        const auto [c0, c1] = split_triangle_longest_edge(parent);
        split_storage[slot0] = c0;
        prims[cand.prim_pos] = make_prim_info(c0, uint32_t(n) + slot0);

        const uint32_t slot1 = uint32_t(split_storage.size());
        split_storage.push_back(c1);
        split_orig_indices.push_back(orig_idx);
        const uint32_t pos1 = uint32_t(prims.size());
        prims.push_back(make_prim_info(c1, uint32_t(n) + slot1));
        ++splits_done;

        const uint8_t next_depth = uint8_t(cand.depth + 1);
        if (next_depth < presplit_max_depth) {
            const float s0 = eval_outlier_score(prims[cand.prim_pos].bounds, c0);
            if (s0 > 0.0f) {
                heap.push_back({s0, cand.prim_pos, next_depth});
                std::push_heap(heap.begin(), heap.end(), cand_less);
            }
            const float s1 = eval_outlier_score(prims[pos1].bounds, c1);
            if (s1 > 0.0f) {
                heap.push_back({s1, pos1, next_depth});
                std::push_heap(heap.begin(), heap.end(), cand_less);
            }
        }
    }
}

// Newton steps of a ray towards a bead's surface, BEAD_NEWTON_STEPS in pathtrace.comp.
constexpr int bead_newton_steps = 12;
// Distance from a bead's surface at which a ray has reached it, in mm, BEAD_TOLERANCE in pathtrace.comp.
constexpr float bead_tolerance = 1e-4f;

// Distance from the flat region of a bead minus its radius, and its gradient, in the bead's frame:
// bead_distance() in pathtrace.comp.
float bead_distance(const Vec3f& p, float length, float flat_half_width, float radius, Vec3f& grad)
{
    const Vec2f v{p.x() - std::clamp(p.x(), 0.0f, length), p.y()};
    const float dl2 = v.squaredNorm();
    if (dl2 <= flat_half_width * flat_half_width) {
        grad = Vec3f{0.0f, 0.0f, p.z() >= 0.0f ? 1.0f : -1.0f};
        return std::abs(p.z()) - radius;
    }
    const float dl = std::sqrt(dl2);
    const float s = dl - flat_half_width;
    const Vec2f h = v * (s / dl);
    const Vec3f delta{h.x(), h.y(), p.z()};
    const float dist = delta.norm();
    grad = dist > 0.0f ? Vec3f(delta / dist) : Vec3f::UnitZ();
    return dist - radius;
}

// Distance from o along d, at most t_max, at which a ray from outside reaches the surface of a bead,
// or -1: bead_newton() in pathtrace.comp. The distance from the flat region is convex along the ray,
// so Newton's method from outside converges monotonically and never steps through the surface.
float bead_newton(const Vec3f& o, const Vec3f& d, float t_max, float length, float flat_half_width, float radius)
{
    float t = 0.0f;
    for (int i = 0; i < bead_newton_steps; ++i) {
        Vec3f grad;
        const float f = bead_distance(o + t * d, length, flat_half_width, radius, grad);
        if (f <= bead_tolerance)
            return t;
        const float slope = grad.dot(d);
        if (slope >= 0.0f)
            return -1.0f;
        t -= f / slope;
        if (t > t_max)
            return -1.0f;
    }
    return -1.0f;
}

} // namespace

Eigen::Matrix3f path_trace_bead_frame(const PathTraceBead& bead)
{
    const Vec3f segment = bead.p1 - bead.p0;
    const float length = segment.norm();
    const Vec3f axis = length > 1e-6f ? Vec3f(segment / length) : Vec3f::UnitX();
    Vec3f right{axis.y(), -axis.x(), 0.0f};
    const float right_length = right.norm();
    right = right_length > 1e-4f ? Vec3f(right / right_length) : Vec3f::UnitX();
    Eigen::Matrix3f frame;
    frame << axis, right, right.cross(axis);
    return frame;
}

void path_trace_bead_bounds(const PathTraceBead& bead, Vec3f& min, Vec3f& max)
{
    // The disk of the flat region lies in the plane of the segment and its right; the round sides
    // reach the radius further in every direction.
    const Eigen::Matrix3f frame = path_trace_bead_frame(bead);
    const Vec3f disk = (frame.col(0).cwiseAbs2() + frame.col(1).cwiseAbs2()).cwiseSqrt() * bead.flat_half_width();
    const Vec3f extent = disk + Vec3f::Constant(bead.radius());
    min = bead.p0.cwiseMin(bead.p1) - extent;
    max = bead.p0.cwiseMax(bead.p1) + extent;
}

bool intersect_path_trace_bead(const PathTraceBead& bead, const Vec3f& origin, const Vec3f& direction, float& t_in, float& t_out)
{
    const Eigen::Matrix3f frame = path_trace_bead_frame(bead);
    const float length = (bead.p1 - bead.p0).norm();
    const float flat = bead.flat_half_width();
    const float radius = bead.radius();
    // The ray in the bead's frame, from p0, which keeps the precision of a bead far from the origin.
    const Vec3f o = frame.transpose() * (origin - bead.p0);
    const Vec3f d = frame.transpose() * direction;
    const float reach = flat + radius;
    const Vec3f lo{-reach, -reach, -radius};
    const Vec3f hi{length + reach, reach, radius};
    float t0 = std::numeric_limits<float>::lowest();
    float t1 = std::numeric_limits<float>::max();
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(d[axis]) < 1e-12f) {
            if (o[axis] < lo[axis] || o[axis] > hi[axis])
                return false;
            continue;
        }
        const float a = (lo[axis] - o[axis]) / d[axis];
        const float b = (hi[axis] - o[axis]) / d[axis];
        t0 = std::max(t0, std::min(a, b));
        t1 = std::min(t1, std::max(a, b));
    }
    if (t1 < t0)
        return false;
    // The ray's line passes the stadium section of the bead's body on one side: a miss.
    const float side = std::abs(d.z() * o.y() - d.y() * o.z()) - std::abs(flat * d.z());
    if (side > 0.0f && side * side > radius * radius * (d.y() * d.y() + d.z() * d.z()))
        return false;
    const float entry = bead_newton(o + t0 * d, d, t1 - t0, length, flat, radius);
    if (entry < 0.0f)
        return false;
    t_in = t0 + entry;
    const float exit = bead_newton(o + t1 * d, -d, t1 - t0, length, flat, radius);
    t_out = exit >= 0.0f ? t1 - exit : t_in;
    return true;
}

Vec3f path_trace_bead_normal(const PathTraceBead& bead, const Vec3f& point)
{
    const Eigen::Matrix3f frame = path_trace_bead_frame(bead);
    Vec3f grad;
    bead_distance(frame.transpose() * (point - bead.p0), (bead.p1 - bead.p0).norm(), bead.flat_half_width(), bead.radius(), grad);
    return frame * grad;
}

PathTraceGpuScene build_path_trace_gpu_scene(const std::vector<PathTraceTriangle>& triangles, const std::atomic<bool>* cancel_token, bool with_normals, bool with_shadings)
{
    if (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
        return {};
    const size_t orig_count = triangles.size();
    std::vector<PrimInfo> prims(orig_count);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, orig_count),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t i = range.begin(); i < range.end(); ++i) {
                const PathTraceTriangle& tri = triangles[i];
                PrimInfo& p = prims[i];
                p.bounds.include(tri.a);
                p.bounds.include(tri.b);
                p.bounds.include(tri.c);
                p.centroid = (tri.a + tri.b + tri.c) * (1.0f / 3.0f);
                p.index = uint32_t(i);
            }
        });

    std::vector<PathTraceTriangle> split_storage;
    std::vector<uint32_t> split_orig_indices;
    presplit_outlier_triangles(triangles, prims, split_storage, split_orig_indices, cancel_token);
    if (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
        return {};

    const BvhBuilder bvh(std::move(prims), leaf_triangle_count, cancel_token);
    const auto fetch_tri = [&](uint32_t idx) -> std::pair<const PathTraceTriangle&, uint32_t> {
        if (idx < uint32_t(orig_count))
            return {triangles[idx], idx};
        const size_t s = size_t(idx) - orig_count;
        return {split_storage[s], split_orig_indices[s]};
    };
    PathTraceGpuScene packed = pack_path_trace_scene(bvh, fetch_tri, [](const PathTraceTriangle& source, PathTraceGpuTriangle& slot) {
        const Vec3f e1 = source.b - source.a;
        const Vec3f e2 = source.c - source.a;
        for (size_t axis = 0; axis < 3; ++axis) {
            slot.a[axis] = source.a[axis];
            slot.b[axis] = e1[axis];
            slot.c[axis] = e2[axis];
        }
    }, with_shadings);
    if (!with_normals || packed.triangles.empty())
        return packed;
    const std::vector<PrimInfo>& sorted_prims = bvh.prims();
    packed.normals.resize(packed.triangles.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, packed.triangles.size()),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t i = range.begin(); i < range.end(); ++i) {
                const auto [source, orig_idx] = fetch_tri(sorted_prims[i].index);
                (void) orig_idx;
                packed.normals[i] = {source.vertex_normals[0], source.vertex_normals[1], source.vertex_normals[2], source.smooth ? 1u : 0u};
            }
        });
    return packed;
}

PathTraceGpuScene build_path_trace_gpu_scene(const std::vector<PathTraceBead>& beads, const std::atomic<bool>* cancel_token, bool with_shadings)
{
    if (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
        return {};
    std::vector<PrimInfo> prims(beads.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, beads.size()),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t i = range.begin(); i < range.end(); ++i) {
                PrimInfo& p = prims[i];
                path_trace_bead_bounds(beads[i], p.bounds.min, p.bounds.max);
                p.centroid = 0.5f * (beads[i].p0 + beads[i].p1);
                p.index = uint32_t(i);
            }
        });
    const BvhBuilder bvh(std::move(prims), leaf_bead_count, cancel_token);
    const auto fetch_bead = [&](uint32_t idx) -> std::pair<const PathTraceBead&, uint32_t> {
        return {beads[idx], idx};
    };
    return pack_path_trace_scene(bvh, fetch_bead, [](const PathTraceBead& source, PathTraceGpuTriangle& slot) {
        const Vec3f segment = source.p1 - source.p0;
        const float len = segment.norm();
        const Vec3f unit_axis = len > 1e-6f ? Vec3f(segment / len) : Vec3f::UnitX();
        for (size_t axis = 0; axis < 3; ++axis) {
            slot.a[axis] = source.p0[axis];
            slot.b[axis] = unit_axis[axis];
        }
        slot.c[0] = source.flat_half_width();
        slot.c[1] = source.radius();
        slot.c[2] = len;
    }, with_shadings);
}

PathTraceGpuKmEntry compute_path_trace_km_entry(float r, float g, float b)
{
    constexpr double LAYER_RESIDUAL = 0.015;
    constexpr double LAYER_MAX_EXTINCTION = 16.0;
    constexpr double SAUNDERSON_OUTSIDE = 0.04;
    constexpr double SAUNDERSON_INSIDE = 0.6;
    constexpr double SAUNDERSON_DENOM_BASE = (1.0 - SAUNDERSON_OUTSIDE) * (1.0 - SAUNDERSON_INSIDE);

    const auto saunderson_inside = [](double observed) {
        return observed / (SAUNDERSON_DENOM_BASE + SAUNDERSON_INSIDE * observed);
    };

    const double observed_l = std::clamp(0.2126 * double(r) + 0.7152 * double(g) + 0.0722 * double(b), 0.005, 0.995);
    const double transmission_distance = 0.6 + (3.5 - 0.6) * std::sqrt(observed_l);
    const double l = std::clamp(saunderson_inside(observed_l), 0.005, 0.995);
    const double a_l = 1.0 + (1.0 - l) * (1.0 - l) / (2.0 * l);
    const double b_l = (1.0 - l * l) / (2.0 * l);
    const double scattering = (std::asinh(b_l / LAYER_RESIDUAL) - std::atanh(b_l / a_l)) / (b_l * transmission_distance);

    PathTraceGpuKmEntry entry;
    const std::array<double, 3> rgb{double(r), double(g), double(b)};
    for (size_t ch = 0; ch < 3; ++ch) {
        const double c = std::clamp(saunderson_inside(rgb[ch]), 0.005, 0.995);
        const double b_ch = (1.0 - c * c) / (2.0 * c);
        entry.c[ch] = float(c);
        entry.k_eff[ch] = float(std::min(b_ch * scattering, LAYER_MAX_EXTINCTION));
    }
    entry.c[3] = 0.0f;
    entry.k_eff[3] = 0.0f;
    return entry;
}

} // namespace Slic3r
