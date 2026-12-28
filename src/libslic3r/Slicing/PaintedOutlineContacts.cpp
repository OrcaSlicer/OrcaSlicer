#include "PaintedOutlineContacts.hpp"

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Int128.hpp"

#include <algorithm>
#include <cassert>
#include <unordered_map>

namespace Slic3r {

namespace {

// The segment runs from point idx of the ring to the next point of the ring, cyclically.
struct SegmentRef
{
    size_t ring;
    size_t idx;
};

struct SegmentBox
{
    SegmentRef segment;
    coord_t    min_x, max_x, min_y, max_y;
};

struct Split
{
    SegmentRef segment;
    Point      point;
    // Position of the point along the segment, used to order several points inserted into one segment.
    int64_t along;
};

struct InexactContacts
{
    // Pairs of positions closer to each other than the tolerance.
    std::vector<std::pair<Point, Point>> merges;
    // Vertices closer than the tolerance to the inside of a segment.
    std::vector<Split> splits;
    // Two segments cross away from any vertex, or run on top of each other.
    bool overlap = false;

    bool has_vertex_contacts() const { return !merges.empty() || !splits.empty(); }
};

enum class PointContact { None, AtFirst, AtSecond, Inside };

inline int64_t sqr_distance(const Point& a, const Point& b)
{
    const int64_t dx = int64_t(a.x()) - int64_t(b.x()), dy = int64_t(a.y()) - int64_t(b.y());
    return dx * dx + dy * dy;
}

inline int orientation(const Point& a, const Point& b, const Point& c)
{
    return Int128::sign_determinant_2x2(int64_t(b.x()) - int64_t(a.x()), int64_t(b.y()) - int64_t(a.y()), int64_t(c.x()) - int64_t(a.x()),
                                        int64_t(c.y()) - int64_t(a.y()));
}

// Where does p touch the segment a-b? p is not an end point of the segment.
// All the decisions are exact, there is no floating point arithmetic involved.
PointContact contact_of_point(const Point& p, const Point& a, const Point& b, const int64_t tolerance_sqr, int64_t& along)
{
    if (sqr_distance(p, a) <= tolerance_sqr)
        return PointContact::AtFirst;
    if (sqr_distance(p, b) <= tolerance_sqr)
        return PointContact::AtSecond;
    const int64_t dx = int64_t(b.x()) - int64_t(a.x()), dy = int64_t(b.y()) - int64_t(a.y());
    const int64_t wx = int64_t(p.x()) - int64_t(a.x()), wy = int64_t(p.y()) - int64_t(a.y());
    const int64_t length_sqr = dx * dx + dy * dy;
    along                    = wx * dx + wy * dy;
    if (along <= 0 || along >= length_sqr)
        return PointContact::None;
    // distance = |cross| / length, compared with the tolerance without a division or a square root.
    const int64_t cross = dx * wy - dy * wx;
    return Int128::sign_determinant_2x2(cross, tolerance_sqr, length_sqr, cross) <= 0 ? PointContact::Inside : PointContact::None;
}

template<class PointsPtr> inline const Point& first_point(const std::vector<PointsPtr>& rings, const SegmentRef& s)
{
    return (*rings[s.ring])[s.idx];
}

template<class PointsPtr> inline const Point& second_point(const std::vector<PointsPtr>& rings, const SegmentRef& s)
{
    const Points& ring = *rings[s.ring];
    return ring[s.idx + 1 == ring.size() ? 0 : s.idx + 1];
}

// Finds every contact that is not exact. With stop_at_first the search ends at the first one found.
template<class PointsPtr>
InexactContacts find_inexact_contacts(const std::vector<PointsPtr>& rings, const coord_t tolerance, const bool stop_at_first = false)
{
    InexactContacts         out;
    std::vector<SegmentBox> boxes;
    size_t                  count = 0;
    for (const Points* ring : rings)
        count += ring->size();
    if (count < 2)
        return out;

    boxes.reserve(count);
    int64_t total_x = 0, total_y = 0;
    for (size_t ring_idx = 0; ring_idx < rings.size(); ++ring_idx) {
        const Points& ring = *rings[ring_idx];
        for (size_t idx = 0; idx < ring.size(); ++idx) {
            const Point &a = ring[idx], &b = ring[idx + 1 == ring.size() ? 0 : idx + 1];
            boxes.push_back(
                {{ring_idx, idx}, std::min(a.x(), b.x()), std::max(a.x(), b.x()), std::min(a.y(), b.y()), std::max(a.y(), b.y())});
            total_x += int64_t(boxes.back().max_x) - boxes.back().min_x;
            total_y += int64_t(boxes.back().max_y) - boxes.back().min_y;
        }
    }

    // Sweep along the axis with the shorter total projection so long parallel edges leave the search quickly.
    // Only the boxes change axes. All contact tests use the original coordinates and ring indices.
    if (total_y < total_x)
        for (SegmentBox& box : boxes) {
            std::swap(box.min_x, box.min_y);
            std::swap(box.max_x, box.max_y);
        }
    std::sort(boxes.begin(), boxes.end(), [](const SegmentBox& a, const SegmentBox& b) { return a.min_x < b.min_x; });

    const int64_t tolerance_sqr = int64_t(tolerance) * int64_t(tolerance);

    // End points of the first segment against the second segment.
    auto touch = [&](const Point& p, const SegmentRef& other, const Point& c, const Point& d) {
        if (p == c || p == d)
            return false;
        int64_t along = 0;
        switch (contact_of_point(p, c, d, tolerance_sqr, along)) {
        case PointContact::AtFirst: out.merges.emplace_back(p, c); return true;
        case PointContact::AtSecond: out.merges.emplace_back(p, d); return true;
        case PointContact::Inside: out.splits.push_back({other, p, along}); return true;
        default: return false;
        }
    };

    for (size_t i = 0; i < boxes.size(); ++i) {
        const SegmentBox& left = boxes[i];
        const Point &     a = first_point(rings, left.segment), &b = second_point(rings, left.segment);
        const int64_t     limit = int64_t(left.max_x) + tolerance;
        for (size_t j = i + 1; j < boxes.size() && boxes[j].min_x <= limit; ++j) {
            const SegmentBox& right = boxes[j];
            if (int64_t(right.min_y) > int64_t(left.max_y) + tolerance || int64_t(left.min_y) > int64_t(right.max_y) + tolerance)
                continue;
            const Point &c = first_point(rings, right.segment), &d = second_point(rings, right.segment);
            if ((a == c && b == d) || (a == d && b == c)) {
                // The same segment twice: a wall or a gap of zero width.
                out.overlap = true;
                if (stop_at_first)
                    return out;
                continue;
            }
            bool touching = touch(a, right.segment, c, d);
            touching |= touch(b, right.segment, c, d);
            touching |= touch(c, left.segment, a, b);
            touching |= touch(d, left.segment, a, b);
            // A proper crossing with no vertex close enough to snap.
            if (!touching && a != c && a != d && b != c && b != d && orientation(a, b, c) * orientation(a, b, d) < 0 &&
                orientation(c, d, a) * orientation(c, d, b) < 0)
                out.overlap = true;
            if (stop_at_first && (touching || out.overlap))
                return out;
        }
    }
    return out;
}

// Removes repeated points and spikes of zero width. A ring that degenerates is emptied.
void clean_ring(Points& ring)
{
    // Use the processed prefix as a stack. Dropping a spike may expose another one.
    size_t end = 0;
    for (const Point& p : ring) {
        if (end > 0 && ring[end - 1] == p)
            continue;
        if (end >= 2 && ring[end - 2] == p)
            --end;
        else
            ring[end++] = p;
    }
    // The same two rules across the seam of the ring.
    size_t begin = 0;
    while (end - begin >= 3) {
        if (ring[end - 1] == ring[begin] || ring[end - 2] == ring[begin])
            --end;
        else if (ring[end - 1] == ring[begin + 1])
            ++begin;
        else
            break;
    }
    if (end - begin < 3)
        ring.clear();
    else {
        ring.resize(end);
        ring.erase(ring.begin(), ring.begin() + begin);
    }
}

// Positions closer than the tolerance are united transitively, the smallest position of a group wins.
std::unordered_map<Point, Point, PointHash> merge_targets(const std::vector<std::pair<Point, Point>>& merges)
{
    // Use the result map as the union-find forest. Roots have no entry.
    std::unordered_map<Point, Point, PointHash> targets;
    auto                                        root = [&targets](Point p) {
        auto it = targets.find(p);
        while (it != targets.end()) {
            p           = it->second;
            auto parent = targets.find(p);
            if (parent != targets.end())
                it->second = parent->second;
            it = parent;
        }
        return p;
    };
    for (const auto& [from, to] : merges) {
        const Point a = root(from), b = root(to);
        if (a != b)
            targets.emplace(std::max(a, b), std::min(a, b));
    }
    for (auto& entry : targets)
        entry.second = root(entry.second);
    return targets;
}

void apply_contacts(const std::vector<Points*>& rings, InexactContacts& contacts, OutlineContactStats& stats)
{
    // Insert from the back of each ring to keep the indices of the remaining splits valid.
    std::sort(contacts.splits.begin(), contacts.splits.end(), [](const Split& l, const Split& r) {
        if (l.segment.ring != r.segment.ring)
            return l.segment.ring < r.segment.ring;
        if (l.segment.idx != r.segment.idx)
            return l.segment.idx > r.segment.idx;
        if (l.along != r.along)
            return l.along > r.along;
        return l.point < r.point;
    });
    const Split* previous = nullptr;
    for (const Split& split : contacts.splits) {
        // Both segments ending in a vertex report it, insert it once.
        if (previous == nullptr || previous->segment.ring != split.segment.ring || previous->segment.idx != split.segment.idx ||
            previous->point != split.point) {
            Points& ring = *rings[split.segment.ring];
            ring.insert(ring.begin() + split.segment.idx + 1, split.point);
            ++stats.split_segments;
        }
        previous = &split;
    }

    const auto targets = merge_targets(contacts.merges);
    for (Points* ring : rings) {
        if (!targets.empty())
            for (Point& p : *ring)
                if (const auto it = targets.find(p); it != targets.end()) {
                    p = it->second;
                    ++stats.merged_vertices;
                }
        clean_ring(*ring);
    }
}

template<class Outlines> auto rings_of(Outlines& outlines)
{
    std::vector<decltype(&outlines.front().contour.points)> rings;
    rings.reserve(number_polygons(outlines));
    for (auto& outline : outlines) {
        rings.emplace_back(&outline.contour.points);
        for (auto& hole : outline.holes)
            rings.emplace_back(&hole.points);
    }
    return rings;
}

void remove_emptied_rings(ExPolygons& outlines)
{
    for (ExPolygon& outline : outlines)
        remove_degenerate(outline.holes);
    outlines.erase(std::remove_if(outlines.begin(), outlines.end(), [](const ExPolygon& outline) { return outline.contour.points.empty(); }),
                   outlines.end());
}

} // namespace

OutlineContactStats make_outline_contacts_exact(ExPolygons& outlines, const coord_t tolerance)
{
    assert(tolerance > 0);
    // One pass settles everything seen so far in practice. Moving a segment by up to the tolerance
    // may bring it within the tolerance of another vertex, which the next pass picks up.
    constexpr int max_passes   = 32;
    constexpr int max_rebuilds = 3;

    OutlineContactStats stats;
    for (;;) {
        const auto rings = rings_of(outlines);
        bool       exact = false;
        int        pass  = 0;
        for (; pass < max_passes; ++pass) {
            InexactContacts contacts = find_inexact_contacts(rings, tolerance);
            if (!contacts.has_vertex_contacts()) {
                exact = !contacts.overlap;
                break;
            }
            apply_contacts(rings, contacts, stats);
        }
        if (pass > 0)
            remove_emptied_rings(outlines);
        if (exact)
            return stats;
        if (stats.rebuilds == max_rebuilds) {
            stats.exact = false;
            return stats;
        }
        // The rings really overlap, or share a whole edge. Clipper resolves both exactly,
        // contours are positive and holes negative.
        outlines = union_ex(to_polygons(outlines), pftPositive);
        ++stats.rebuilds;
    }
}

bool has_inexact_outline_contacts(const ExPolygons& outlines, const coord_t tolerance)
{
    const InexactContacts contacts = find_inexact_contacts(rings_of(outlines), tolerance, true);
    return contacts.has_vertex_contacts() || contacts.overlap;
}

} // namespace Slic3r
