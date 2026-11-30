#include "WallBand.hpp"

#include "AABBTreeLines.hpp"
#include "Arachne/WallToolPaths.hpp"
#include "Arachne/utils/ExtrusionJunction.hpp"
#include "Arachne/utils/ExtrusionLine.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Flow.hpp"
#include "Geometry.hpp"
#include "Layer.hpp"
#include "Line.hpp"
#include "Model.hpp"
#include "PerimeterGenerator.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "Surface.hpp"
#include "SurfaceZoneDistance.hpp"
#include "TriangleMesh.hpp"
#include "WallThicknessField.hpp"
#include "libslic3r.h"

#include <admesh/stl.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r {

// Unit normals at the vertices of a closed polygon, pointing to the right of its direction: out of
// the material for a CCW contour and for a CW hole. At a vertex, the mean of the two edge normals.
static std::vector<Vec2d> vertex_normals(const Points &pts)
{
    auto edge_normal = [&pts](size_t i) -> Vec2d {
        const Vec2d v = (pts[(i + 1) % pts.size()] - pts[i]).cast<double>();
        const double l = v.norm();
        return l > 0. ? Vec2d(v.y() / l, - v.x() / l) : Vec2d(Vec2d::Zero());
    };
    std::vector<Vec2d> out;
    out.reserve(pts.size());
    Vec2d prev = edge_normal(pts.size() - 1);
    for (size_t i = 0; i < pts.size(); ++ i) {
        const Vec2d next = edge_normal(i);
        const Vec2d n    = prev + next;
        const double l   = n.norm();
        out.emplace_back(l > 0. ? Vec2d(n / l) : next);
        prev = next;
    }
    return out;
}

std::optional<WallBand> build_wall_band(const ExPolygon &island, const WallThicknessSampler &thickness, const WallBandParams &params)
{
    const double spacing = std::max<double>(scale_(params.sample_spacing), SCALED_EPSILON);

    // Simplifying drops vertices too close for the offset. It rarely splits or drops an island; then
    // take the island as it is.
    ExPolygons simplified = island.simplify(SCALED_EPSILON);
    ExPolygon  resampled  = simplified.size() == 1 ? std::move(simplified.front()) : island;

    // One delta per vertex of the contour and of each hole, negative to offset into the material.
    std::vector<std::vector<float>> deltas;
    deltas.reserve(resampled.holes.size() + 1);
    bool all_base = true;
    for (size_t idx = 0; idx <= resampled.holes.size(); ++ idx) {
        Polygon &poly = idx == 0 ? resampled.contour : resampled.holes[idx - 1];
        poly.points   = resample_polygon(poly.points, spacing);
        if (poly.points.size() < 3)
            return std::nullopt;
        const std::vector<WallThicknessSample> samples = thickness(poly.points, vertex_normals(poly.points));
        assert(samples.size() == poly.points.size());
        if (samples.size() != poly.points.size())
            return std::nullopt;
        std::vector<float> &ds = deltas.emplace_back();
        ds.reserve(samples.size());
        for (const WallThicknessSample &sample : samples) {
            double t = std::max(0., sample.thickness);
            if (std::abs(t - sample.base) > params.thickness_tolerance)
                all_base = false;
            // Too thin to print: no walls here, so the band ends where a taper to no walls gets this thin.
            if (t < params.min_band_width)
                t = 0.;
            ds.emplace_back(- float(scale_(t)));
        }
    }

    // Base thickness everywhere: the stock walls are the right answer.
    if (all_base)
        return std::nullopt;

    // Where the island is narrower than 2t the offset vanishes, so the band takes the whole island
    // there. Where t = 0 the offset runs along the resampled contour, so the band below is empty there.
    WallBand out;
    out.inner = variable_offset_inner_ex(resampled, deltas);
    // Pieces of inner region too small to fill go to the band.
    const double min_area = std::max<double>(sqr(scale_(params.min_band_width)), sqr(double(SCALED_EPSILON)));
    out.inner.erase(std::remove_if(out.inner.begin(), out.inner.end(), [min_area](const ExPolygon &expoly) { return expoly.area() < min_area; }),
                    out.inner.end());
    // The band's outer edge is the resampled contour the offset was built from, so no sliver is left
    // between the two where t = 0.
    out.band = diff_ex(resampled, to_polygons(out.inner));
    return out;
}

float wall_band_transition_angle(float configured_angle, double min_taper_ratio)
{
    // The raised angle, and the distribution count of 1 set along with it, apply to all of the island's walls, not
    // only the taper's.
    static const double max_angle = print_config_def.get("wall_transition_angle")->max;
    return float(std::min(max_angle, std::max<double>(configured_angle, Geometry::rad2deg(std::atan(1. / min_taper_ratio)) + 5.)));
}

namespace {

// A modifier, and the part it modifies.
using ModifierOnPart = std::pair<const ModelVolume*, const ModelVolume*>;

// The region of a modifier in one height range of an object.
struct TaperModifier
{
    const ModelVolume *volume;
    const PrintRegion *region;
    // The region of the volume it modifies, a part or another modifier.
    const PrintRegion *parent;
    // The part at the root of the volumes it modifies, and the part's region.
    const ModelVolume *part;
    const PrintRegion *part_region;
};

// The modifier regions of each height range of the object, in the order of the volume regions. A modifier nested in
// another one has a region over the part and one over the outer modifier's region, the latter coming later.
std::vector<std::vector<TaperModifier>> taper_modifiers(const PrintObject &object)
{
    std::vector<std::vector<TaperModifier>> out;
    if (const PrintObjectRegions *regions = object.shared_regions(); regions != nullptr)
        for (const PrintObjectRegions::LayerRangeRegions &layer_range : regions->layer_ranges) {
            std::vector<TaperModifier> &range = out.emplace_back();
            for (const PrintObjectRegions::VolumeRegion &volume_region : layer_range.volume_regions) {
                if (volume_region.parent < 0 || volume_region.region == nullptr)
                    continue;
                int root = volume_region.parent;
                while (layer_range.volume_regions[root].parent >= 0)
                    root = layer_range.volume_regions[root].parent;
                range.push_back({ volume_region.model_volume, volume_region.region, layer_range.volume_regions[volume_region.parent].region,
                                  layer_range.volume_regions[root].model_volume, layer_range.volume_regions[root].region });
            }
        }
    return out;
}

// The volume's mesh in the frame the layers were sliced in, see PrintObjectSlice.cpp.
indexed_triangle_set sliced_volume_mesh(const PrintObject &object, const ModelVolume &volume)
{
    indexed_triangle_set its = volume.mesh().its;
    its_transform(its, object.trafo_sliced() * volume.get_matrix(), true);
    return its;
}

// The height of the object's tallest layer.
double object_max_layer_height(const PrintObject &object)
{
    double out = 0.;
    for (const Layer *layer : object.layers())
        out = std::max(out, layer->height);
    return out;
}

} // namespace

std::shared_ptr<const WallThicknessField> build_wall_thickness_field(const PrintObject &object, std::vector<const ModelVolume*> *inconsistent_modifiers)
{
    // One zone per modifier and part. A modifier nested in another one has a region over the part and one over
    // the outer modifier's region; the latter comes later and wins, so its base is the outer modifier's walls.
    // The zone spans the object's whole height, so the modifier gets one only if its Taper settings are the same in
    // every height range it appears in, and it shares walls in all of them.
    struct Candidate
    {
        WallTaperZone zone;
        size_t       compatible   = 0;
        size_t       incompatible = 0;
        bool         consistent   = true;
    };
    std::map<ModifierOnPart, Candidate> candidates;
    std::vector<const ModelVolume*>     parts;
    const PrintRegion                  *first_part_region = nullptr;
    for (const std::vector<TaperModifier> &range : taper_modifiers(object)) {
        // What the range gives each modifier and part: its zone, or none if no region of it shares walls.
        std::map<ModifierOnPart, std::optional<WallTaperZone>> in_range;
        for (const TaperModifier &taper : range) {
            const PrintRegion &modifier = *taper.region;
            const PrintRegion &parent   = *taper.parent;
            if (modifier.taper_key().wall_base < 0)
                continue;
            auto &entry = in_range[{ taper.volume, taper.part }];
            // Only a modifier whose region shares the walls of its parent's, see PrintObject::make_perimeters().
            if (! Layer::shares_tapered_walls(*object.print(), modifier, parent))
                continue;
            if (first_part_region == nullptr)
                first_part_region = taper.part_region;
            auto it_part = std::find(parts.begin(), parts.end(), taper.part);
            WallTaperZone zone;
            zone.part            = size_t(it_part - parts.begin());
            zone.base_wall_loops = modifier.taper_key().wall_base;
            zone.wall_loops      = modifier.config().wall_loops.value;
            zone.taper_ratio     = modifier.config().wall_transition_taper_ratio.value;
            if (it_part == parts.end())
                parts.emplace_back(taper.part);
            entry = std::move(zone);
        }
        for (auto &[key, zone] : in_range) {
            Candidate &candidate = candidates[key];
            if (! zone) {
                ++ candidate.incompatible;
                continue;
            }
            if (candidate.compatible > 0 && (zone->base_wall_loops != candidate.zone.base_wall_loops || zone->wall_loops != candidate.zone.wall_loops ||
                                             zone->taper_ratio != candidate.zone.taper_ratio))
                candidate.consistent = false;
            candidate.zone = std::move(*zone);
            ++ candidate.compatible;
        }
    }
    std::map<ModifierOnPart, WallTaperZone> zones;
    for (auto &[volumes, candidate] : candidates) {
        if (candidate.compatible == 0)
            continue;
        if (candidate.incompatible > 0 || ! candidate.consistent) {
            if (inconsistent_modifiers != nullptr && std::find(inconsistent_modifiers->begin(), inconsistent_modifiers->end(), volumes.first) == inconsistent_modifiers->end())
                inconsistent_modifiers->emplace_back(volumes.first);
            continue;
        }
        zones.emplace(volumes, std::move(candidate.zone));
    }
    if (zones.empty())
        return nullptr;

    std::vector<indexed_triangle_set> part_meshes;
    part_meshes.reserve(parts.size());
    for (const ModelVolume *part : parts)
        part_meshes.emplace_back(sliced_volume_mesh(object, *part));
    std::vector<WallTaperZone> zone_list;
    zone_list.reserve(zones.size());
    for (auto &[volumes, zone] : zones) {
        zone.mesh = sliced_volume_mesh(object, *volumes.first);
        zone_list.emplace_back(std::move(zone));
    }

    const PrintObjectConfig &config = object.config();
    WallThicknessFieldParams params;
    // The thicknesses are multiples of the spacing of the inner walls, as Arachne lays them.
    params.bead_width = first_part_region->flow(object, frPerimeter, config.layer_height.value).spacing();
    // A contour lies off its part's surface by the largest of: elephant foot compensation and XY compensation,
    // which move it in or out, and half a layer, the slice plane's distance from the layer's top or bottom on
    // a slope. at_contour() looks it up another contour_offset_fraction * w outside on top of that.
    params.surface_tolerance = WallThicknessField::contour_offset_fraction * params.bead_width +
        std::max({ config.elefant_foot_compensation.value, std::abs(config.xy_contour_compensation.value),
                   std::abs(config.xy_hole_compensation.value), 0.5 * object_max_layer_height(object) });
    return WallThicknessField::build(part_meshes, zone_list, params);
}

std::optional<WallBandPaths> wall_band_paths(const PerimeterGenerator &generator, const Surface &surface, const ExPolygons &island,
                                             const Arachne::WallToolPathsParams &params)
{
    const WallThicknessField *field = generator.wall_thickness_field;
    if (field == nullptr || island.empty())
        return std::nullopt;
    const PrintRegionConfig &config = *generator.config;
    const BoundingBox extents = get_extents(island);
    // A box needs some height to be defined: the layer's.
    if (! field->may_affect(BoundingBoxf3(Vec3d(unscaled(extents.min.x()), unscaled(extents.min.y()), generator.slice_z - 0.5 * generator.layer_height),
                                          Vec3d(unscaled(extents.max.x()), unscaled(extents.max.y()), generator.slice_z + 0.5 * generator.layer_height))))
        return std::nullopt;

    // Wall paths the band does not support yet, see WallBand.hpp. Only one wall on top surfaces is not among them:
    // the band wins, and process_arachne() skips the one-wall-top second pass for an island with a band. The
    // options act only with the shell or infill they apply to, as in PerimeterGenerator::process_arachne(). An
    // island within reach of a zone that takes one keeps the stock walls, which the object reports.
    unsigned skip = 0;
    if (config.only_one_wall_first_layer && config.bottom_shell_layers.value > 0 && generator.layer_id == generator.object_config->raft_layers)
        skip |= wbsOnlyOneWallFirstLayer;
    if (config.alternate_extra_wall && config.sparse_infill_density.value > 0)
        skip |= wbsAlternateExtraWall;
    if (config.detect_overhang_wall && config.extra_perimeters_on_overhangs)
        skip |= wbsExtraWallsOnOverhangs;
    if (surface.extra_perimeters != 0)
        skip |= wbsExtraPerimeters;
    if (skip != 0) {
        field->note_skipped(skip);
        return std::nullopt;
    }

    // The field's thicknesses are multiples of its bead width, the band's of the layer's.
    const double w            = field->bead_width();
    const double layer_w      = generator.perimeter_flow.spacing();
    const double to_layer     = layer_w / w;
    // The walls where no zone reaches are the part's, but the generator's config is a modifier's if it covers the
    // whole cross-section.
    int base_loops = config.wall_loops.value;
    if (generator.compatible_regions != nullptr)
        for (const LayerRegion *layer_region : *generator.compatible_regions)
            if (&layer_region->region().config() == &config && layer_region->region().taper_key().wall_base >= 0)
                base_loops = layer_region->region().taper_key().wall_base;
    const double default_base = base_loops * w;
    // Brick bond: the taper moves by a quarter of a drop spacing towards the zone on even layers, away on odd ones.
    const double shift = generator.layer_id % 2 == 0 ? 0.25 : -0.25;
    const WallThicknessSampler sampler = [&](const Points &points, const std::vector<Vec2d> &normals) {
        std::vector<Vec2d> unscaled_points;
        unscaled_points.reserve(points.size());
        for (const Point &point : points)
            unscaled_points.emplace_back(unscaled(point));
        std::vector<WallThicknessSample> out;
        out.reserve(points.size());
        for (const WallThickness &t : field->at_contour(unscaled_points, normals, generator.slice_z, shift, default_base))
            out.push_back({ t.thickness * to_layer, t.base * to_layer });
        return out;
    };
    const WallBandParams band_params = WallBandParams::for_bead_width(layer_w, std::max(params.min_bead_width, params.min_feature_size));

    bool       has_band = false;
    ExPolygons band, inner;
    for (const ExPolygon &piece : island)
        if (std::optional<WallBand> piece_band = build_wall_band(piece, sampler, band_params)) {
            has_band = true;
            append(band, std::move(piece_band->band));
            append(inner, std::move(piece_band->inner));
        } else {
            // A piece at its base thickness takes the same walls, so that one wall count fits all pieces.
            ExPolygons piece_inner = offset_ex(piece, - float(scale_(default_base * to_layer)));
            append(band, diff_ex(piece, piece_inner));
            append(inner, std::move(piece_inner));
        }
    if (! has_band)
        return std::nullopt;

    WallBandPaths out;
    out.outline     = to_polygons(band);
    out.loop_number = std::max<int>(int(std::lround(field->max_thickness() / w)), config.wall_loops.value);
    out.params      = params;
    out.params.wall_distribution_count = 1;
    // Arachne suppresses a bead count drop on a wedge narrower than its transition angle, and the taper's inner
    // edge runs at atan(1 / rho) to its contour, so the angle is raised 5 degrees above that, in both directions.
    out.params.wall_transition_angle = wall_band_transition_angle(params.wall_transition_angle, field->min_taper_ratio());
    out.infill_contour = union_ex(inner);
    return out;
}

// Not renumber_inner_walls_by_depth() of PerimeterGenerator.cpp: that renumbers whole lines by the walls they touch and
// cannot split one where its depth changes, which a wall along a taper needs. The two can number the same geometry
// differently.
void number_wall_band_insets(std::vector<Arachne::VariableWidthLines> &perimeters, const ExPolygons &island, coord_t spacing)
{
    // The island's outline, and whether each of its lines lies on a contour rather than a hole.
    Lines             lines;
    std::vector<bool> on_contour;
    for (const ExPolygon &expolygon : island)
        for (size_t i = 0; i <= expolygon.holes.size(); ++ i) {
            Lines polygon_lines = (i == 0 ? expolygon.contour : expolygon.holes[i - 1]).lines();
            on_contour.insert(on_contour.end(), polygon_lines.size(), i == 0);
            append(lines, std::move(polygon_lines));
        }
    const AABBTreeLines::LinesDistancer<Line> outline(std::move(lines));
    Lines wall_lines;
    for (const Arachne::VariableWidthLines &walls : perimeters)
        for (const Arachne::ExtrusionLine &line : walls)
            for (size_t i = 1; i < line.junctions.size(); ++ i)
                wall_lines.emplace_back(line.junctions[i - 1].p, line.junctions[i].p);
    const AABBTreeLines::LinesDistancer<Line> all_walls(std::move(wall_lines));

    // The inset at a point of a wall: the number of walls the line from it to the nearest point of the outline
    // crosses. Arachne widens beads where a wall count does not fit, so a distance divided by the spacing would
    // miscount them. Crossings less than a quarter of the spacing apart are one wall, the point's own among them.
    const double gap      = 0.25 * double(spacing);
    auto         inset_at = [&](const Point &p) {
        const Point to(std::get<2>(outline.distance_from_lines_extra<false>(p)).cast<coord_t>());
        size_t      count = 0;
        double      last  = 0.;
        for (const auto &crossing : all_walls.intersections_with_line<true>(Line(p, to)))
            if (const double s = (crossing.first - p).cast<double>().norm(); s - last >= gap) {
                ++ count;
                last = s;
            }
        return count;
    };

    std::vector<Arachne::VariableWidthLines> numbered;
    auto add = [&numbered](Arachne::ExtrusionLine &&line, size_t inset) {
        line.inset_idx = inset;
        for (Arachne::ExtrusionJunction &junction : line.junctions)
            junction.perimeter_index = inset;
        if (numbered.size() <= inset)
            numbered.resize(inset + 1);
        numbered[inset].emplace_back(std::move(line));
    };

    // A junction of a wall and the inset from it on, or one added where the inset changes.
    struct Node
    {
        Arachne::ExtrusionJunction junction;
        size_t                     inset;
        bool                       split;
    };
    auto between = [](const Arachne::ExtrusionJunction &a, const Arachne::ExtrusionJunction &b, double t) {
        return Arachne::ExtrusionJunction(Point((a.p.cast<double>() + t * (b.p - a.p).cast<double>()).cast<coord_t>()),
                                          coord_t(double(a.w) + t * double(b.w - a.w)), 0);
    };
    // Adds the points between a and b, from t0 at inset0 to t1 at inset1, where the inset changes, to 10 microns.
    const double resolution = scaled<double>(0.01);
    auto add_splits = [&](auto &self, const Arachne::ExtrusionJunction &a, const Arachne::ExtrusionJunction &b, double t0, size_t inset0,
                          double t1, size_t inset1, std::vector<Node> &nodes) -> void {
        if (inset0 == inset1)
            return;
        const Arachne::ExtrusionJunction middle = between(a, b, 0.5 * (t0 + t1));
        if ((t1 - t0) * (b.p - a.p).cast<double>().norm() < resolution) {
            nodes.push_back({ middle, inset1, true });
            return;
        }
        const size_t inset = inset_at(middle.p);
        self(self, a, b, t0, inset0, 0.5 * (t0 + t1), inset, nodes);
        self(self, a, b, 0.5 * (t0 + t1), inset, t1, inset1, nodes);
    };

    // A run of a wall at one inset, from one split to the next.
    struct Piece
    {
        std::vector<Arachne::ExtrusionJunction> junctions;
        size_t                                  inset;
        double length() const
        {
            double sum = 0.;
            for (size_t i = 1; i < junctions.size(); ++ i)
                sum += (junctions[i].p - junctions[i - 1].p).cast<double>().norm();
            return sum;
        }
    };
    // Joins piece `k` and the piece after it (the first, after the last of a closed wall) into one at `inset`.
    auto join_with_next = [](std::vector<Piece> &pieces, size_t k, size_t inset) {
        const size_t next = (k + 1) % pieces.size();
        Piece        joined { std::move(pieces[k].junctions), inset };
        joined.junctions.insert(joined.junctions.end(), std::make_move_iterator(pieces[next].junctions.begin() + 1),
                                std::make_move_iterator(pieces[next].junctions.end()));
        pieces[k] = std::move(joined);
        pieces.erase(pieces.begin() + next);
    };

    for (Arachne::VariableWidthLines &walls : perimeters)
        for (Arachne::ExtrusionLine &line : walls) {
            std::vector<Arachne::ExtrusionJunction> &junctions = line.junctions;
            if (line.is_closed && junctions.size() > 1 && junctions.front().p == junctions.back().p)
                junctions.pop_back();
            if (junctions.size() < 2) {
                if (! junctions.empty())
                    add(std::move(line), inset_at(junctions.front().p));
                continue;
            }
            const size_t        n = junctions.size();
            std::vector<size_t> insets;
            insets.reserve(n);
            for (const Arachne::ExtrusionJunction &junction : junctions)
                insets.emplace_back(inset_at(junction.p));

            std::vector<Node> nodes;
            for (size_t i = 0; i < (line.is_closed ? n : n - 1); ++ i) {
                const size_t next = (i + 1) % n;
                nodes.push_back({ junctions[i], insets[i], false });
                // The inset is sampled about every spacing along the segment, so that a change within a long one is found.
                const size_t samples  = std::max<size_t>(1, size_t(std::ceil((junctions[next].p - junctions[i].p).cast<double>().norm() / double(spacing))));
                size_t       previous = insets[i];
                for (size_t s = 1; s <= samples; ++ s) {
                    const double t     = double(s) / double(samples);
                    const size_t inset = s == samples ? insets[next] : inset_at(between(junctions[i], junctions[next], t).p);
                    add_splits(add_splits, junctions[i], junctions[next], double(s - 1) / double(samples), previous, t, inset, nodes);
                    previous = inset;
                }
            }
            if (line.is_closed) {
                // Start at a split, so that every piece runs from one to the next.
                const auto first_split = std::find_if(nodes.begin(), nodes.end(), [](const Node &node) { return node.split; });
                if (first_split != nodes.end())
                    std::rotate(nodes.begin(), first_split, nodes.end());
                nodes.push_back(nodes.front());
            } else
                nodes.push_back({ junctions.back(), insets.back(), false });

            // The pieces from split to split.
            std::vector<Piece> pieces;
            size_t             begin = 0;
            for (size_t i = 1; i < nodes.size(); ++ i)
                if (nodes[i].split || i + 1 == nodes.size()) {
                    Piece piece { {}, nodes[begin].inset };
                    for (size_t j = begin; j <= i; ++ j)
                        piece.junctions.emplace_back(nodes[j].junction);
                    pieces.emplace_back(std::move(piece));
                    begin = i;
                }

            // A piece shorter than a bead takes the inset of its longer neighbour along the wall, which is a closed
            // wall's other end as well; neighbours at one inset are one piece.
            const bool closed = line.is_closed;
            while (pieces.size() > 1) {
                const size_t count = pieces.size();
                size_t       same  = count;
                for (size_t i = 0; i < (closed ? count : count - 1) && same == count; ++ i)
                    if (pieces[i].inset == pieces[(i + 1) % count].inset)
                        same = i;
                if (same < count) {
                    join_with_next(pieces, same, pieces[same].inset);
                    continue;
                }
                size_t shortest = count;
                double shortest_length = double(spacing);
                for (size_t i = 0; i < count; ++ i)
                    if (const double length = pieces[i].length(); length < shortest_length) {
                        shortest        = i;
                        shortest_length = length;
                    }
                if (shortest == count)
                    break;
                const bool   has_prev  = closed || shortest > 0;
                const bool   has_next  = closed || shortest + 1 < count;
                const size_t prev      = (shortest + count - 1) % count;
                const size_t next      = (shortest + 1) % count;
                const bool   use_prev  = has_prev && (! has_next || pieces[prev].length() >= pieces[next].length());
                if (use_prev)
                    join_with_next(pieces, prev, pieces[prev].inset);
                else
                    join_with_next(pieces, shortest, pieces[next].inset);
            }

            if (pieces.size() == 1) {
                // The wall keeps its line, a closed one running clockwise when it follows a contour and counterclockwise
                // when it follows a hole, see Arachne::ExtrusionLine::is_contour(), as most of its junctions do.
                junctions = std::move(pieces.front().junctions);
                if (line.is_closed) {
                    // Each sampled junction votes with the length of wall around it, so that a short stretch of many
                    // junctions along a faceted hole does not outvote long straight sides. The closing junction repeats
                    // the first and is left out.
                    const size_t        count = junctions.size() - 1;
                    std::vector<double> cumulative(count + 1, 0.);
                    for (size_t i = 0; i < count; ++ i)
                        cumulative[i + 1] = cumulative[i] + (junctions[i + 1].p - junctions[i].p).cast<double>().norm();
                    const size_t        step = std::max<size_t>(1, count / 32);
                    std::vector<size_t> sampled;
                    for (size_t i = 0; i < count; i += step)
                        sampled.push_back(i);
                    double on_contour_length = 0., total_length = 0.;
                    for (size_t k = 0; k < sampled.size(); ++ k) {
                        const size_t i     = sampled[k];
                        const size_t after = sampled[(k + 1) % sampled.size()];
                        const size_t before = sampled[(k + sampled.size() - 1) % sampled.size()];
                        const double to_next = after > i ? cumulative[after] - cumulative[i] : cumulative[count] - cumulative[i] + cumulative[after];
                        const double from_prev = i > before ? cumulative[i] - cumulative[before] : cumulative[count] - cumulative[before] + cumulative[i];
                        const double weight = 0.5 * (to_next + from_prev);
                        total_length += weight;
                        if (on_contour[std::get<1>(outline.distance_from_lines_extra<false>(junctions[i].p))])
                            on_contour_length += weight;
                    }
                    if (line.is_contour() != (2. * on_contour_length >= total_length))
                        std::reverse(junctions.begin(), junctions.end());
                }
                add(std::move(line), pieces.front().inset);
                continue;
            }
            for (Piece &piece : pieces) {
                Arachne::ExtrusionLine out(0, line.is_odd);
                out.junctions = std::move(piece.junctions);
                if (out.getLength() > 0)
                    add(std::move(out), piece.inset);
            }
        }
    perimeters = std::move(numbered);
}

} // namespace Slic3r
