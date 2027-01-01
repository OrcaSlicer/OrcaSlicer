#include "RaycastTree.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <vector>

#include <Eigen/Geometry>

#include "AABBTreeIndirect.hpp"
#include "Point.hpp"
#include "admesh/stl.h"

namespace Slic3r {

namespace {

using Box = AABBTreeIndirect::Tree3f::BoundingBox;

constexpr int BINS             = 16;
constexpr size_t MAX_LEAF_SIZE = 8;
// Deeper nodes are split in half, which bounds the traversal stack.
constexpr int MAX_SAH_DEPTH = 64;

float half_area(const Box& box)
{
    const Vec3f size = box.sizes();
    return size.x() * size.y() + size.y() * size.z() + size.z() * size.x();
}

// Sort key that puts the leaves of the source tree in depth-first order.
uint64_t depth_first_order(size_t leaf)
{
    uint64_t order = uint64_t(leaf) + 1;
    while (order < (uint64_t(1) << 40))
        order <<= 1;
    return order;
}

} // namespace

RaycastTree::RaycastTree(const indexed_triangle_set& its, const AABBTreeIndirect::Tree3f& source) : m_source(source)
{
    if (source.empty())
        return;
    std::vector<size_t> source_nodes;
    source_nodes.reserve(its.indices.size());
    for (size_t i = 0; i < source.nodes().size(); ++i)
        if (source.node(i).is_valid() && source.node(i).is_leaf())
            source_nodes.push_back(i);
    m_nodes.reserve(source_nodes.size());
    m_triangles.reserve(source_nodes.size());
    m_nodes.emplace_back();
    this->build(its, source_nodes, 0, 0, source_nodes.size(), 0);
}

void RaycastTree::build(
    const indexed_triangle_set& its, std::vector<size_t>& source_nodes, size_t node_idx, size_t begin, size_t end, int depth)
{
    const auto center = [this](size_t source_node) -> Vec3f { return m_source.node(source_node).bbox.center(); };

    Box box, centers;
    for (size_t i = begin; i < end; ++i) {
        box.extend(m_source.node(source_nodes[i]).bbox);
        centers.extend(center(source_nodes[i]));
    }
    m_nodes[node_idx].bounds[0] = box.min();
    m_nodes[node_idx].bounds[1] = box.max();

    const size_t count   = end - begin;
    const Vec3f extent   = centers.sizes();
    const auto bin_index = [&](size_t source_node, int axis) {
        // std::min() with this order of arguments maps NaN to the last bin.
        return int(std::min(float(BINS - 1), (center(source_node)[axis] - centers.min()[axis]) * (float(BINS) / extent[axis])));
    };

    size_t middle   = begin;
    float best_cost = float(count) * half_area(box);
    int best_axis   = -1;
    int best_bin    = 0;
    for (int axis = 0; axis < 3 && count > 2 && depth < MAX_SAH_DEPTH; ++axis) {
        if (!(extent[axis] > 1e-6f))
            continue;
        Box boxes[BINS];
        size_t counts[BINS] = {};
        for (size_t i = begin; i < end; ++i) {
            const int bin = bin_index(source_nodes[i], axis);
            boxes[bin].extend(m_source.node(source_nodes[i]).bbox);
            ++counts[bin];
        }
        float right_cost[BINS];
        Box side;
        size_t side_count = 0;
        for (int bin = BINS - 1; bin > 0; --bin) {
            side.extend(boxes[bin]);
            side_count += counts[bin];
            right_cost[bin] = side_count == 0 ? 0.f : float(side_count) * half_area(side);
        }
        side.setEmpty();
        side_count = 0;
        for (int bin = 0; bin + 1 < BINS; ++bin) {
            side.extend(boxes[bin]);
            side_count += counts[bin];
            if (side_count == 0 || side_count == count)
                continue;
            const float cost = half_area(box) + float(side_count) * half_area(side) + right_cost[bin + 1];
            if (cost < best_cost) {
                best_cost = cost;
                best_axis = axis;
                best_bin  = bin;
            }
        }
    }
    if (best_axis >= 0)
        middle = std::partition(source_nodes.begin() + begin, source_nodes.begin() + end,
                                [&](size_t source_node) { return bin_index(source_node, best_axis) <= best_bin; }) -
                 source_nodes.begin();
    else if (count > MAX_LEAF_SIZE)
        middle = begin + count / 2;

    if (middle == begin) {
        m_nodes[node_idx].first = int(m_triangles.size());
        m_nodes[node_idx].count = int(count);
        for (size_t i = begin; i < end; ++i) {
            const stl_triangle_vertex_indices& face = its.indices[m_source.node(source_nodes[i]).idx];
            m_triangles.push_back({its.vertices[face(0)], its.vertices[face(1)], its.vertices[face(2)], source_nodes[i]});
        }
        return;
    }

    const size_t first = m_nodes.size();
    m_nodes.resize(first + 2);
    m_nodes[node_idx].first = int(first);
    m_nodes[node_idx].count = 0;
    this->build(its, source_nodes, first, begin, middle, depth + 1);
    this->build(its, source_nodes, first + 1, middle, end, depth + 1);
}

// Calls on_hit(triangle, distance, limit) for the triangles hit no further than limit, which on_hit may lower.
template<typename OnHit> void RaycastTree::traverse(const Vec3f& origin, const Vec3f& dir, const OnHit& on_hit) const
{
    if (m_nodes.empty())
        return;

    const Vec3f inv_dir    = dir.cwiseInverse();
    const Vec3d origin_d   = origin.cast<double>();
    const Vec3d dir_d      = dir.cast<double>();
    const Vec3d inv_dir_d  = dir_d.cwiseInverse();
    const int near_side[3] = {inv_dir.x() < 0.f, inv_dir.y() < 0.f, inv_dir.z() < 0.f};
    float limit            = std::numeric_limits<float>::infinity();

    const auto enters = [&](const Node& node, float& enter) {
        float leave = std::numeric_limits<float>::max();
        enter       = 0.f;
        for (int axis = 0; axis < 3; ++axis) {
            // This order of arguments ignores NaN, the distance to a side the ray runs along.
            enter = std::max(enter, (node.bounds[near_side[axis]][axis] - origin[axis]) * inv_dir[axis]);
            leave = std::min(leave, (node.bounds[1 - near_side[axis]][axis] - origin[axis]) * inv_dir[axis]);
        }
        // Widens the box by more than the rounding error.
        enter *= 0.999999f;
        return enter <= leave * 1.000001f && enter <= limit;
    };
    // Rejects the rays that the source tree rejects at its leaf box, such as one running along an x side of it.
    const auto enters_source_box = [&](const Triangle& triangle) {
        return AABBTreeIndirect::detail::ray_box_intersect_invdir(origin_d, inv_dir_d,
                                                                  m_source.node(triangle.source_node).bbox.cast<double>(), 0.,
                                                                  std::numeric_limits<double>::infinity());
    };

    struct Pending
    {
        int node;
        float enter;
    };
    Pending stack[MAX_SAH_DEPTH + 32];
    size_t stack_size = 0;
    float enter;
    if (enters(m_nodes.front(), enter))
        stack[stack_size++] = {0, enter};
    while (stack_size > 0) {
        const Pending pending = stack[--stack_size];
        if (pending.enter > limit)
            continue;
        const Node* node = &m_nodes[pending.node];
        while (node != nullptr && node->count == 0) {
            const Node* left  = &m_nodes[node->first];
            const Node* right = left + 1;
            float left_enter, right_enter;
            const bool enters_left  = enters(*left, left_enter);
            const bool enters_right = enters(*right, right_enter);
            if (enters_left && enters_right) {
                assert(stack_size < std::size(stack));
                const bool right_first = right_enter < left_enter;
                stack[stack_size++]    = right_first ? Pending{node->first, left_enter} : Pending{node->first + 1, right_enter};
                node                   = right_first ? right : left;
            } else
                node = enters_left ? left : enters_right ? right : nullptr;
        }
        if (node == nullptr)
            continue;
        for (int i = node->first; i < node->first + node->count; ++i) {
            const Triangle& triangle = m_triangles[i];
            double t, u, v;
            if (AABBTreeIndirect::detail::intersect_triangle(origin_d, dir_d, triangle.a, triangle.b, triangle.c, t, u, v, 0.000001) &&
                t > 0. && float(t) <= limit && enters_source_box(triangle))
                on_hit(triangle, float(t), limit);
        }
    }
}

int RaycastTree::first_hit(const Vec3f& origin, const Vec3f& dir) const
{
    const Triangle* best = nullptr;
    this->traverse(origin, dir, [&best](const Triangle& triangle, float distance, float& limit) {
        if (best == nullptr || distance < limit || depth_first_order(triangle.source_node) < depth_first_order(best->source_node)) {
            best  = &triangle;
            limit = distance;
        }
    });
    return best == nullptr ? -1 : int(m_source.node(best->source_node).idx);
}

void RaycastTree::all_hits(const Vec3f& origin, const Vec3f& dir, std::vector<int>& faces) const
{
    faces.clear();
    this->traverse(origin, dir, [this, &faces](const Triangle& triangle, float, float&) {
        faces.push_back(int(m_source.node(triangle.source_node).idx));
    });
}

} // namespace Slic3r
