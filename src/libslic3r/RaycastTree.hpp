#pragma once

#include <cstddef>
#include <vector>

#include "AABBTreeIndirect.hpp"
#include "Point.hpp"
#include "admesh/stl.h"

namespace Slic3r {

// Ray casting tree split by the surface area heuristic, faster than AABBTreeIndirect::Tree on long thin triangles.
// Returns the same hits as AABBTreeIndirect::Tree, also when several triangles are equally distant.
class RaycastTree
{
public:
    // The mesh and the source tree built over it have to outlive this tree.
    RaycastTree(const indexed_triangle_set& its, const AABBTreeIndirect::Tree3f& source);

    // Index of the first face hit, or -1.
    int first_hit(const Vec3f& origin, const Vec3f& dir) const;
    // Replaces the content of faces with the indices of all faces hit, in no particular order.
    void all_hits(const Vec3f& origin, const Vec3f& dir, std::vector<int>& faces) const;

private:
    struct Node
    {
        Vec3f bounds[2];
        int first; // first of two adjacent children, or first triangle of a leaf
        int count; // number of triangles, 0 for an inner node
    };
    struct Triangle
    {
        Vec3f a, b, c;
        size_t source_node;
    };

    void build(std::vector<size_t>& source_nodes, size_t node_idx, size_t begin, size_t end, int depth);
    template<typename OnHit> void traverse(const Vec3f& origin, const Vec3f& dir, const OnHit& on_hit) const;

    const indexed_triangle_set& m_its;
    const AABBTreeIndirect::Tree3f& m_source;
    std::vector<Node> m_nodes;
    std::vector<Triangle> m_triangles;
};

} // namespace Slic3r
