#include "slic3r/GUI/Widgets/ConnectionLines.hpp"

#include <catch2/catch_test_macros.hpp>

#include <wx/gdicmn.h>

#include <algorithm>
#include <cstddef>
#include <set>
#include <vector>

using namespace Slic3r::GUI;

namespace {

constexpr int TOP     = 0;
constexpr int BOTTOM  = 100;
constexpr int SPACING = 10;

using Route = std::vector<wxPoint>;

// One line per lane, 100 pixels apart, each to the 80 pixel wide box whose number `targets` gives.
std::vector<Route> route(const std::vector<int> &targets)
{
    std::vector<ConnectionLine> lines;
    for (size_t i = 0; i < targets.size(); ++i) {
        ConnectionLine line;
        line.source_x     = 50 + 100 * int(i);
        line.target_id    = targets[i];
        line.target_left  = 100 * (targets[i] - 1) + 10;
        line.target_right = line.target_left + 80;
        line.target_y     = BOTTOM;
        lines.push_back(line);
    }
    return route_connection_lines(lines, TOP, BOTTOM, SPACING);
}

bool touch(const wxPoint &a1, const wxPoint &a2, const wxPoint &b1, const wxPoint &b2)
{
    return std::max(std::min(a1.x, a2.x), std::min(b1.x, b2.x)) <= std::min(std::max(a1.x, a2.x), std::max(b1.x, b2.x)) &&
           std::max(std::min(a1.y, a2.y), std::min(b1.y, b2.y)) <= std::min(std::max(a1.y, a2.y), std::max(b1.y, b2.y));
}

int crossings(const std::vector<Route> &routes)
{
    int count = 0;
    for (size_t a = 0; a < routes.size(); ++a)
        for (size_t b = a + 1; b < routes.size(); ++b)
            for (size_t i = 1; i < routes[a].size(); ++i)
                for (size_t j = 1; j < routes[b].size(); ++j)
                    count += touch(routes[a][i - 1], routes[a][i], routes[b][j - 1], routes[b][j]);
    return count;
}

} // namespace

TEST_CASE("Two lines cross once when their targets are in the other order than their sources, and never otherwise", "[ConnectionLines]")
{
    constexpr int LANES = 5;
    constexpr int BOXES = 4;
    int           lists = 1;
    for (int lane = 0; lane < LANES; ++lane)
        lists *= BOXES;

    std::vector<std::vector<int>> wrong;
    for (int list = 0; list < lists; ++list) {
        std::vector<int> targets;
        for (int lane = 0, rest = list; lane < LANES; ++lane, rest /= BOXES)
            targets.push_back(rest % BOXES + 1);
        int reversed = 0;
        for (size_t i = 0; i < targets.size(); ++i)
            for (size_t j = i + 1; j < targets.size(); ++j)
                reversed += targets[i] > targets[j];
        if (crossings(route(targets)) != reversed)
            wrong.push_back(targets);
    }
    CHECK(wrong == std::vector<std::vector<int>>());
}

TEST_CASE("A line goes straight down to a box below its source", "[ConnectionLines]")
{
    for (const Route &points : route({1, 2, 3}))
        CHECK(points.size() == 2);
}

TEST_CASE("Every line starts at its source and ends on its box, at a place of its own", "[ConnectionLines]")
{
    const std::vector<int>   targets{2, 1, 1, 3, 2};
    const std::vector<Route> routes = route(targets);
    REQUIRE(routes.size() == targets.size());
    std::set<int> ends;
    for (size_t i = 0; i < routes.size(); ++i) {
        CHECK(routes[i].front() == wxPoint(50 + 100 * int(i), TOP));
        CHECK(routes[i].back().y == BOTTOM);
        CHECK(routes[i].back().x >= 100 * (targets[i] - 1) + 10);
        CHECK(routes[i].back().x <= 100 * (targets[i] - 1) + 90);
        ends.insert(routes[i].back().x);
    }
    CHECK(ends.size() == routes.size());
}
