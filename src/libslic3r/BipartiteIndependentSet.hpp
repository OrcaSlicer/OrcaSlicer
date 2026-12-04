#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace Slic3r {

struct BipartiteIndependentSet {
    std::vector<size_t> left, right;
};

// Each side is already conflict-free. Find the largest compatible subset of
// their union. An interrupted search never returns an incomplete certificate.
template<class Stop>
std::optional<BipartiteIndependentSet> maximum_bipartite_independent_set(
    const std::vector<std::vector<size_t>>& conflicts, size_t right_count, Stop stop)
{
    const size_t left_count = conflicts.size();
    std::vector<size_t> left_mate(left_count, right_count), right_mate(right_count, left_count);
    // Most placement conflicts are local. A greedy matching leaves only the
    // ambiguous neighborhoods to resolve with augmenting paths.
    for (size_t l = 0; l < left_count; ++l) {
        for (size_t r : conflicts[l]) {
            if (stop()) return {};
            if (right_mate[r] == left_count) {
                left_mate[l] = r;
                right_mate[r] = l;
                break;
            }
        }
    }
    std::vector<size_t> frontier, parent(right_count);
    for (;;) {
        if (stop()) return {};
        frontier.clear();
        std::fill(parent.begin(), parent.end(), left_count);
        for (size_t l = 0; l < left_count; ++l)
            if (left_mate[l] == right_count) frontier.push_back(l);

        size_t end = right_count;
        for (size_t i = 0; i < frontier.size() && end == right_count; ++i) {
            const size_t l = frontier[i];
            for (size_t r : conflicts[l]) {
                if (stop()) return {};
                if (r == left_mate[l] || parent[r] != left_count) continue;
                parent[r] = l;
                if (right_mate[r] == left_count) { end = r; break; }
                frontier.push_back(right_mate[r]);
            }
        }
        if (end == right_count) {
            // König's theorem: the reachable left vertices and unreachable
            // right vertices complement a minimum vertex cover.
            BipartiteIndependentSet result;
            result.left = std::move(frontier);
            for (size_t r = 0; r < right_count; ++r)
                if (parent[r] == left_count) result.right.push_back(r);
            return result;
        }
        while (end != right_count) {
            const size_t l = parent[end];
            right_mate[end] = l;
            std::swap(end, left_mate[l]);
        }
    }
}

} // namespace Slic3r
