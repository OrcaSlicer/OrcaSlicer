#include "ConnectionLines.hpp"

#include <wx/colour.h>
#include <wx/dc.h>
#include <wx/gdicmn.h>
#include <wx/pen.h>
#include <wx/peninfobase.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

// The x where each line ends, in the order of the sources on each box. Where the box has room, that is two thirds of spacing
// off every other line's end and source_x, or a third on a crowded box.
static std::vector<int> target_ends(const std::vector<ConnectionLine> &lines, int spacing)
{
    std::map<int, std::vector<size_t>> lines_of_target;
    for (size_t i = 0; i < lines.size(); ++i)
        lines_of_target[lines[i].target_id].push_back(i);

    std::vector<int> ends(lines.size());
    std::set<int>    used;
    const auto       is_free = [&](int x, size_t line, int end_distance, int source_distance) {
        const auto near_end = used.upper_bound(x - end_distance);
        if (near_end != used.end() && *near_end < x + end_distance)
            return false;
        for (size_t i = 0; i < lines.size(); ++i)
            if (i != line && std::abs(lines[i].source_x - x) < source_distance)
                return false;
        return true;
    };
    const int third = std::max(1, spacing / 3);
    // The free x nearest to x, at most reach away and between left and right, or x when there is none.
    const auto nearest_free = [&](int x, size_t line, int end_distance, int reach, int left, int right) {
        for (const auto &[to_end, to_source] : {std::make_pair(end_distance, end_distance), std::make_pair(end_distance, third), std::make_pair(third, third),
                                                 std::make_pair(1, 1)})
            for (int d = 0; d <= reach; ++d)
                for (const int candidate : {x + d, x - d})
                    if (candidate >= left && candidate <= right && is_free(candidate, line, to_end, to_source))
                        return candidate;
        return x;
    };
    for (auto &[target, on_target] : lines_of_target) {
        std::stable_sort(on_target.begin(), on_target.end(), [&lines](size_t a, size_t b) { return lines[a].source_x < lines[b].source_x; });
        const int    left  = lines[on_target.front()].target_left;
        const int    right = std::max(left, lines[on_target.front()].target_right);
        const size_t count = on_target.size();
        const int    gap   = count > 1 ? std::clamp((right - left) / int(count - 1), 1, std::max(1, spacing)) : 0;
        const int    first = (left + right - gap * int(count - 1)) / 2;
        for (size_t k = 0; k < count; ++k) {
            const size_t line = on_target[k];
            const int    x    = std::clamp(first + gap * int(k), left, right);
            // Less than half the gap, so that the lines of one box keep their order.
            const int reach        = count > 1 ? (gap - 1) / 2 : spacing;
            const int end_distance = count > 1 && gap < spacing ? third : 2 * third;
            ends[line]             = nearest_free(x, line, end_distance, reach, left, right);
            used.insert(ends[line]);
        }
    }
    return ends;
}

// The place of each line's horizontal part, counted from the top, where a line goes above another when that order has fewer
// crossings.
static std::vector<int> track_order(const std::vector<ConnectionLine> &lines, const std::vector<int> &ends)
{
    const size_t count   = lines.size();
    const auto   crosses = [&](int x, size_t line) {
        const auto [left, right] = std::minmax(lines[line].source_x, ends[line]);
        return x > left && x < right;
    };
    // How often the first vertical part of lower and the last one of upper cross the other line's horizontal part.
    const auto crossings = [&](size_t upper, size_t lower) {
        return int(crosses(lines[lower].source_x, upper)) + int(crosses(ends[upper], lower));
    };
    std::vector<std::vector<size_t>> below(count);
    std::vector<int>                 above_count(count, 0);
    for (size_t upper = 0; upper < count; ++upper)
        for (size_t lower = 0; lower < count; ++lower)
            if (crossings(upper, lower) < crossings(lower, upper)) {
                below[upper].push_back(lower);
                ++above_count[lower];
            }

    std::vector<int>  order(count, 0);
    std::vector<bool> placed(count, false);
    for (int track = 0; track < int(count); ++track) {
        size_t next = count;
        for (size_t i = 0; i < count; ++i)
            if (!placed[i] && (next == count || std::make_pair(above_count[i], lines[i].source_x) < std::make_pair(above_count[next], lines[next].source_x)))
                next = i;
        placed[next] = true;
        order[next]  = track;
        for (const size_t line : below[next])
            --above_count[line];
    }
    return order;
}

std::vector<std::vector<wxPoint>> route_connection_lines(const std::vector<ConnectionLine> &requested_lines, int top, int bottom, int spacing)
{
    std::vector<ConnectionLine> lines = requested_lines;
    const std::vector<int>      ends  = target_ends(lines, spacing);
    for (size_t i = 0; i < lines.size(); ++i)
        if (std::abs(ends[i] - lines[i].source_x) <= spacing)
            lines[i].source_x = ends[i];
    const std::vector<int> order  = track_order(lines, ends);
    const int              margin = std::min(spacing, (bottom - top) / 4);
    const int              usable = bottom - top - 2 * margin;

    std::vector<std::vector<wxPoint>> routes;
    for (size_t i = 0; i < lines.size(); ++i) {
        const wxPoint start(lines[i].source_x, top);
        const wxPoint end(ends[i], lines[i].target_y);
        if (end.x == start.x) {
            routes.push_back({start, end});
            continue;
        }
        const int track_y = top + margin + usable * (2 * order[i] + 1) / (2 * int(lines.size()));
        routes.push_back({start, wxPoint(start.x, track_y), wxPoint(end.x, track_y), end});
    }
    return routes;
}

void draw_connection_lines(wxDC &dc, const std::vector<ConnectionLine> &lines, int top, int bottom, int spacing)
{
    const std::vector<std::vector<wxPoint>> routes = route_connection_lines(lines, top, bottom, spacing);
    for (const bool in_front : {false, true})
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].in_front != in_front)
                continue;
            dc.SetPen(wxPen(lines[i].color, lines[i].width, lines[i].dashed ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID));
            dc.DrawLines(int(routes[i].size()), routes[i].data());
        }
}

}} // namespace Slic3r::GUI
