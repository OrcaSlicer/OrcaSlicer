#include "FillWave.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

#include "FillBase.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

void FillWave::fill_surface_extrusion(const Surface *surface, const FillParams &params, ExtrusionEntitiesPtr &out)
{
    const size_t first = out.size();
    Fill::fill_surface_extrusion(surface, params, out);
    for (size_t i = first; i < out.size(); ++ i)
        static_cast<ExtrusionEntityCollection*>(out[i])->print_before_walls = true;
}

void FillWave::_fill_surface_single(const FillParams              &params,
                                    unsigned int                   thickness_layers,
                                    const std::pair<float, Point> &direction,
                                    ExPolygon                      expolygon,
                                    Polylines                     &polylines_out)
{
    const double distance = scaled<double>(this->spacing) / params.density;
    if (distance < SCALED_EPSILON)
        return;
    const double   arc_tolerance = 0.01 * distance;
    const double   touching      = 0.01 * distance;
    const Polygons surface       = to_polygons(expolygon);
    // The edges of the surface are no front: there is a wall beside them.
    const Polygons inside        = offset(expolygon, -float(touching));

    const double min_growth = 0.05 * distance * distance;

    // The parts in the air and on the layer below. Slivers of air count as held only beside the support, never out in the air.
    const BoundingBox bbox   = get_extents(surface);
    const float       sliver = float(0.25 * distance);
    Polygons          lower, air, held;
    if (params.lower_slices != nullptr)
        lower = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*params.lower_slices, bbox.inflated(10. * distance));
    // A wall thinner than those of this layer ends short of the surface, so look for a support farther and farther away.
    for (int i = 0; i < 20; ++ i) {
        air  = opening(diff(surface, lower), sliver);
        // Anything thinner is lost when it is offset.
        held = opening(diff(intersection(offset(intersection(surface, lower), sliver), surface), air), float(5. * touching));
        if (lower.empty() || area(held) > min_growth)
            break;
        lower = expand(lower, float(0.5 * distance));
    }
    // What the waves cover up to a distance from the edge of the support, which is negative over the support.
    auto covered_up_to = [&](double reach) {
        return reach > 0. ? intersection(offset(held, float(reach), jtRound, arc_tolerance), surface) : diff(held, offset(air, float(-reach)));
    };

    Polylines  lines;
    Polylines  fronts;
    Point      previous(expolygon.contour.first_point());
    const bool zig_zag = params.pattern == ipWaveZigZag;
    auto append_front = [&](Polylines &&pieces) {
        // Clipping cuts a loop where its polygon starts.
        join_close_ends(pieces, 2. * touching, true);
        pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [distance](const Polyline &pl) { return pl.length() < distance; }), pieces.end());
        append(fronts, pieces);
        while (! pieces.empty()) {
            // Nearest first: to the end of the line before it when zigzagging, else to its start, for lines in the same direction.
            size_t nearest = 0;
            bool   flip    = false;
            double best    = std::numeric_limits<double>::max();
            for (size_t i = 0; i < pieces.size(); ++ i) {
                Polyline &piece = pieces[i];
                if (piece.is_closed()) {
                    const Polygon loop(Points(piece.points.begin(), piece.points.end() - 1));
                    piece = loop.split_at_index(previous.nearest_point_index(loop.points));
                }
                for (const bool from_end : { false, true })
                    if (const double d = ((from_end ? piece.last_point() : piece.first_point()) - previous).cast<double>().norm(); d < best) {
                        best    = d;
                        nearest = i;
                        flip    = from_end;
                    }
            }
            Polyline line = std::move(pieces[nearest]);
            pieces.erase(pieces.begin() + nearest);
            if (line.is_closed())
                line.clip_end(zig_zag ? distance : double(this->loop_clipping));
            else if (flip)
                line.reverse();
            if (! line.is_valid())
                continue;
            previous = zig_zag ? line.last_point() : line.first_point();
            if (zig_zag && ! lines.empty() && best < 1.5 * distance)
                lines.back().append(std::move(line));
            else
                lines.emplace_back(std::move(line));
        }
    };

    Polygons covered;
    double   reach = 0.;
    if (area(air) > min_growth && area(held) > min_growth) {
        // Start as far over the support as the surface goes.
        for (double step = 0.5 * bbox.size().cast<double>().maxCoeff(); step > 0.05 * distance; step *= 0.5)
            if (area(covered_up_to(reach - step - 5. * touching)) > min_growth)
                reach -= step;
        covered = covered_up_to(reach);
    } else {
        // Nothing to start from, so the waves come in from the edges.
        covered = intersection(offset(to_polylines(expolygon), float(3. * touching), jtRound, arc_tolerance, etOpenRound), surface);
        reach   = distance;
    }
    while (! covered.empty()) {
        Polylines front = intersection_pl(to_polylines(covered), inside);
        for (Polyline &piece : front)
            piece.simplify(std::min(0.05 * distance, scaled<double>(params.resolution)));
        append_front(std::move(front));
        // Past the edge of the support each front follows the one before it, also around holes.
        reach += distance;
        Polygons next = reach < distance ? covered_up_to(reach) : intersection(offset(covered, float(distance), jtRound, arc_tolerance), surface);
        // Or each wave would add points to the round corners of the one before it.
        for (Polygon &polygon : next)
            polygon.douglas_peucker(arc_tolerance);
        if (area(next) < area(covered) + min_growth)
            break;
        covered = std::move(next);
    }

    // Lines where two waves meet, or the last one ends short of a wall.
    Polylines gaps;
    for (const ExPolygon &gap : diff_ex(expolygon, offset(fronts, float(0.65 * distance), jtRound, 5. * arc_tolerance, etOpenRound)))
        gap.medial_axis(0.02 * distance, 2. * distance, &gaps);
    append_front(std::move(gaps));

    append(polylines_out, std::move(lines));
}

} // namespace Slic3r
