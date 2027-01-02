#include "FiberInfill.hpp"

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "FiberPerimeters.hpp"
#include "Geometry.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

std::optional<std::vector<FiberInfillStep>> parse_fiber_infill_sequence(const std::string &text)
{
    std::vector<FiberInfillStep> steps;
    std::istringstream           list(text);
    std::string                  item;
    if (text.empty() || text.back() == ',')
        return {};
    while (std::getline(list, item, ',')) {
        std::istringstream       words(item);
        std::vector<std::string> parts;
        for (std::string word; words >> word;)
            parts.push_back(std::move(word));
        if (parts.empty() || parts.size() > 2)
            return {};
        FiberInfillStep step;
        const bool      plain = parts.size() == 1;
        if (parts[0] == "none" && plain) {
        } else if (parts[0] == "spiral" && (plain || parts[1] == "reversed")) {
            step.pattern  = FiberInfillStep::Pattern::Spiral;
            step.reversed = !plain;
        } else if (parts[0] == "lines" || parts[0] == "grid") {
            step.pattern = parts[0] == "lines" ? FiberInfillStep::Pattern::Lines : FiberInfillStep::Pattern::Grid;
            if (!plain) {
                std::istringstream number(parts[1]);
                if (!(number >> step.angle) || !number.eof() || !std::isfinite(step.angle))
                    return {};
            }
        } else
            return {};
        steps.push_back(step);
    }
    if (steps.empty())
        return {};
    return steps;
}

bool has_continuous_fiber(const PrintRegionConfig &config)
{
    return config.fiber_perimeters.value > 0 || config.fiber_infill_pattern.value != FiberInfillPattern::None;
}

FiberInfillStep fiber_infill_step(const PrintRegionConfig &config, size_t layer)
{
    std::string sequence = "none";
    switch (config.fiber_infill_pattern.value) {
    case FiberInfillPattern::None: break;
    case FiberInfillPattern::Lines: sequence = "lines 0, lines 90"; break;
    case FiberInfillPattern::Grid: sequence = "grid 0, grid 90"; break;
    case FiberInfillPattern::Spiral: sequence = "spiral"; break;
    case FiberInfillPattern::SpiralGrid: sequence = "spiral, grid 0, spiral reversed, grid 90"; break;
    case FiberInfillPattern::Custom: sequence = config.fiber_infill_sequence.value; break;
    }
    const auto steps = parse_fiber_infill_sequence(sequence);
    if (!steps)
        return {};
    FiberInfillStep step = (*steps)[layer % steps->size()];
    if (step.pattern == FiberInfillStep::Pattern::Lines || step.pattern == FiberInfillStep::Pattern::Grid)
        step.angle += config.fiber_infill_direction.value;
    return step;
}

namespace {

// Smallest radius of a turn, as for the corners of perimeters.
constexpr double MIN_TURN_RADIUS = 3.2;
constexpr double TURN_STEP       = 9. * PI / 180.;
// Straight part of a row between two turns, at least.
constexpr double MIN_ROW = 4.;

using Span  = std::pair<double, double>;
using Spans = std::vector<Span>;

Spans intersection(const Spans &a, const Spans &b)
{
    Spans out;
    for (const Span &i : a)
        for (const Span &j : b)
            if (const Span both{std::max(i.first, j.first), std::min(i.second, j.second)}; both.first < both.second)
                out.push_back(both);
    return out;
}

// The parts of the horizontal line at y that lie inside.
Spans spans_at(const ExPolygon &area, double y)
{
    std::vector<double> crossings;
    const auto collect = [&](const Polygon &polygon) {
        for (size_t i = 0; i < polygon.size(); ++i) {
            const Vec2d a = unscale(polygon[i]), b = unscale(polygon[i + 1 == polygon.size() ? 0 : i + 1]);
            if ((a.y() <= y) != (b.y() <= y))
                crossings.push_back(a.x() + (b.x() - a.x()) * (y - a.y()) / (b.y() - a.y()));
        }
    };
    collect(area.contour);
    for (const Polygon &hole : area.holes)
        collect(hole);
    std::sort(crossings.begin(), crossings.end());
    Spans out;
    for (size_t i = 0; i + 1 < crossings.size(); i += 2)
        out.emplace_back(crossings[i], crossings[i + 1]);
    return out;
}

// Rows are horizontal here. The caller turns the result by the angle of the step.
class RowPlanner
{
public:
    RowPlanner(const FiberInfillSettings &settings, FiberInfill &result)
        : m_settings(settings), m_width(settings.layout.line_width), m_min_length(settings.layout.strand.min_strand_length() + 0.1), m_angle(Geometry::deg2rad(settings.step.angle)), m_result(result)
    {}

    void lines(const ExPolygon &area)
    {
        const std::vector<double> rows = rows_of(area, m_settings.spacing);
        for (size_t row = 0; row < rows.size(); ++row)
            for (const Span &fitting : row_spans(area, rows[row])) {
                const Span span = lengthened(area, fitting, rows[row]);
                Vec2d a(span.first - m_settings.overlap, rows[row]), b(span.second + m_settings.overlap, rows[row]);
                if (b.x() - a.x() < m_min_length)
                    continue;
                // In turns from both sides, so that the cuts do not lie next to each other.
                if (row % 2 == 1)
                    std::swap(a, b);
                add({a, b});
            }
    }

    // Back and forth, with the widest turns that fit.
    void grid(const ExPolygon &area)
    {
        const size_t before = m_result.lines.size();
        for (double radius = std::max(MIN_TURN_RADIUS, m_settings.layout.corner_radius); radius > 0. && m_result.lines.size() == before;
             radius        = radius > MIN_TURN_RADIUS ? std::max(MIN_TURN_RADIUS, radius - 0.6) : 0.)
            grid(area, radius);
    }

private:
    struct Chain
    {
        std::vector<Vec2d> path;
        Span               span;
        double             y       = 0.;
        // The way the current row goes: 1 or -1.
        double             forward = 1.;
    };

    const FiberInfillSettings &m_settings;
    const double               m_width;
    const double               m_min_length;
    const double               m_angle;
    FiberInfill               &m_result;

    // Rows at the given distance, in the middle of the area.
    std::vector<double> rows_of(const ExPolygon &area, double distance) const
    {
        const BoundingBox box    = get_extents(area);
        const double      low    = unscale<double>(box.min.y()), height = unscale<double>(box.max.y()) - low;
        if (height < 0.98 * m_width)
            return {};
        const int           gaps = std::max(0, int(std::floor((height - m_width) / distance + 0.01)));
        std::vector<double> rows;
        for (int i = 0; i <= gaps; ++i)
            rows.push_back(low + 0.5 * (height - gaps * distance) + i * distance);
        return rows;
    }

    // Where a line of the full width fits in.
    Spans row_spans(const ExPolygon &area, double y) const
    {
        Spans out = spans_at(area, y);
        for (double side : {-0.48, -0.24, 0.24, 0.48})
            out = intersection(out, spans_at(area, y + side * m_width));
        return out;
    }

    // On a slanted border one corner of the line touches it first. Go on until the middle half of the line does.
    Span lengthened(const ExPolygon &area, const Span &span, double y) const
    {
        const Spans middle = intersection(spans_at(area, y - 0.24 * m_width), spans_at(area, y + 0.24 * m_width));
        for (const Span &longer : middle)
            if (longer.first <= span.first && longer.second >= span.second)
                return {std::max(longer.first, span.first - 0.5 * m_width), std::min(longer.second, span.second + 0.5 * m_width)};
        return span;
    }

    bool add(const std::vector<Vec2d> &path)
    {
        Polyline line;
        for (const Vec2d &point : path)
            line.append(Point(scaled<coord_t>(point)));
        if (line.size() < 2 || unscale<double>(line.length()) < m_min_length)
            return false;
        // Checked the way it is printed, as the rounding in the G-code depends on the direction.
        Polyline turned = line;
        turned.rotate(m_angle);
        if (!fiber_can_be_laid(turned, false, m_settings.layout.strand))
            return false;
        append(m_result.covered, area_around(line, 0.5 * scale_(m_width)));
        m_result.lines.push_back(std::move(line));
        return true;
    }

    // From the row at y1 to the one at y2. It begins and ends at x.
    std::vector<Vec2d> turn(double x, double y1, double y2, double radius, double forward) const
    {
        std::vector<Vec2d> out;
        const int          steps = int(std::ceil(0.5 * PI / TURN_STEP));
        for (int i = 0; i <= steps; ++i) {
            const double angle = 0.5 * PI * i / steps;
            out.emplace_back(x + forward * radius * std::sin(angle), y1 + radius * (1. - std::cos(angle)));
        }
        for (int i = 0; i <= steps; ++i) {
            const double angle = 0.5 * PI * i / steps;
            const Vec2d  point(x + forward * radius * std::cos(angle), y2 - radius * (1. - std::sin(angle)));
            if ((point - out.back()).norm() > 0.01)
                out.push_back(point);
        }
        return out;
    }

    // Go on in the span of the next row.
    bool extend(Chain &chain, const Span &span, double y, double radius, const ExPolygons &room) const
    {
        const bool   right = chain.forward > 0.;
        const double begin = chain.path.back().x();
        const double end   = right ? std::min(chain.span.second, span.second) : std::max(chain.span.first, span.first);
        double       x     = end + chain.forward * (m_settings.overlap - radius - 0.5 * m_width);
        for (int i = 0; i < 40; ++i, x -= chain.forward * 0.75) {
            // Both rows need a straight part.
            const double next_end = right ? span.first : span.second;
            if (chain.forward * (x - begin) < MIN_ROW || chain.forward * (x - next_end) < MIN_ROW)
                return false;
            const std::vector<Vec2d> points = turn(x, chain.y, y, radius, chain.forward);
            Polyline                 line;
            for (const Vec2d &point : points)
                line.append(Point(scaled<coord_t>(point)));
            if (!diff_ex(area_around(line, 0.48 * scale_(m_width)), room).empty())
                continue;
            chain.path.insert(chain.path.end(), points.begin(), points.end());
            chain.span    = span;
            chain.y       = y;
            chain.forward = -chain.forward;
            return true;
        }
        return false;
    }

    void finish(Chain &chain)
    {
        chain.path.emplace_back(chain.forward > 0. ? chain.span.second + m_settings.overlap : chain.span.first - m_settings.overlap, chain.y);
        add(chain.path);
    }

    void grid(const ExPolygon &area, double radius)
    {
        const ExPolygons   room = offset_ex(area, float(scale_(m_settings.overlap + 0.01)));
        std::vector<Chain> chains;
        for (double y : rows_of(area, std::max(m_settings.spacing, 2. * radius))) {
            Spans              spans = row_spans(area, y);
            std::vector<Chain> next;
            for (Chain &chain : chains) {
                const auto span = std::find_if(spans.begin(), spans.end(), [&](const Span &candidate) { return extend(chain, candidate, y, radius, room); });
                if (span == spans.end()) {
                    finish(chain);
                    continue;
                }
                spans.erase(span);
                next.push_back(std::move(chain));
            }
            for (const Span &span : spans) {
                Chain chain;
                chain.span = span;
                chain.y    = y;
                chain.path.emplace_back(span.first - m_settings.overlap, y);
                next.push_back(std::move(chain));
            }
            chains = std::move(next);
        }
        for (Chain &chain : chains)
            finish(chain);
    }
};

void mirror(Polyline &line)
{
    for (Point &point : line.points)
        point.x() = -point.x();
}

ExPolygons mirrored(ExPolygons area)
{
    const auto mirror_polygon = [](Polygon &polygon) {
        for (Point &point : polygon.points)
            point.x() = -point.x();
        polygon.reverse();
    };
    for (ExPolygon &expolygon : area) {
        mirror_polygon(expolygon.contour);
        for (Polygon &hole : expolygon.holes)
            mirror_polygon(hole);
    }
    return area;
}

FiberInfill plan_spiral(const ExPolygons &area, const FiberInfillSettings &settings)
{
    FiberPerimeterSettings layout = settings.layout;
    layout.loops       = 10000;
    layout.spacing     = settings.spacing;
    layout.join_loops  = true;
    layout.short_loops = true;
    const ExPolygons rim  = offset_ex(area, float(scale_(settings.overlap)));
    FiberPerimeters  plan = settings.step.reversed ? plan_fiber_perimeters(mirrored(rim), nullptr, layout) : plan_fiber_perimeters(rim, nullptr, layout);
    FiberInfill      out;
    if (settings.step.reversed) {
        for (Polyline &strand : plan.strands)
            mirror(strand);
        plan.covered = mirrored(std::move(plan.covered));
    }
    out.spirals = std::move(plan.strands);
    out.covered = std::move(plan.covered);
    return out;
}

} // namespace

FiberInfill plan_fiber_infill(const ExPolygons &area, const ExPolygons &supported, const FiberInfillSettings &settings)
{
    FiberInfill result;
    // Strips too narrow for a line only cost time.
    const ExPolygons usable = opening_ex(intersection_ex(area, supported), float(scale_(0.45 * settings.layout.line_width)));
    switch (settings.step.pattern) {
    case FiberInfillStep::Pattern::None: break;
    case FiberInfillStep::Pattern::Spiral: return plan_spiral(usable, settings);
    case FiberInfillStep::Pattern::Lines:
    case FiberInfillStep::Pattern::Grid: {
        const double angle = Geometry::deg2rad(settings.step.angle);
        ExPolygons   turned = usable;
        for (ExPolygon &expolygon : turned)
            expolygon.rotate(-angle);
        RowPlanner planner(settings, result);
        if (settings.step.pattern == FiberInfillStep::Pattern::Lines) {
            for (const ExPolygon &expolygon : turned)
                planner.lines(expolygon);
            // The gaps between lines at a lower density stay open.
            const double gap = std::max(0., settings.spacing - settings.layout.line_width);
            if (!result.covered.empty())
                turned = opening_ex(diff_ex(turned, offset_ex(result.covered, float(scale_(gap + 0.01)))), float(scale_(0.45 * settings.layout.line_width)));
        }
        for (const ExPolygon &expolygon : turned)
            planner.grid(expolygon);
        for (Polyline &line : result.lines)
            line.rotate(angle);
        result.covered = union_ex(result.covered);
        for (ExPolygon &expolygon : result.covered)
            expolygon.rotate(angle);
        break;
    }
    }
    return result;
}

} // namespace Slic3r
