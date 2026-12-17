#include "FillWave.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>

#include "FillBase.hpp"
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

    // The waves start from the edges that rest on the layer below, or from all of them if none does.
    Polylines front = to_polylines(expolygon);
    if (this->lower_slices != nullptr)
        if (Polylines supported = intersection_pl(front, *this->lower_slices); ! supported.empty())
            front = std::move(supported);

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

    Polygons covered = intersection(offset(front, float(touching), jtRound, arc_tolerance, etOpenRound), surface);
    while (! covered.empty()) {
        append_front(std::move(front));
        Polygons next = intersection(offset(covered, float(distance), jtRound, arc_tolerance), surface);
        if (area(next) < area(covered) + 0.05 * distance * distance)
            break;
        front = intersection_pl(to_polylines(next), inside);
        for (Polyline &piece : front)
            piece.simplify(std::min(0.05 * distance, scaled<double>(params.resolution)));
        covered = std::move(next);
    }

    // Lines where two waves meet, or the last one ends short of a wall.
    Polylines gaps;
    for (const ExPolygon &gap : diff_ex(expolygon, offset(fronts, float(0.65 * distance), jtRound, arc_tolerance, etOpenRound)))
        gap.medial_axis(0.02 * distance, 2. * distance, &gaps);
    append_front(std::move(gaps));

    append(polylines_out, std::move(lines));
}

} // namespace Slic3r
