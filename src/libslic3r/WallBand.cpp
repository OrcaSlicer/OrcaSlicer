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
#include "Polyline.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "Slicing.hpp"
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
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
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

// Takes the stretches too narrow for infill out of `inner`, the island without its walls, so that they are left to the
// walls as in a stock island. `wall_less` is the contour without walls, beside which there are none to take them.
static void remove_narrow_inner(ExPolygons &inner, const Polylines &wall_less, const WallBandParams &params)
{
    if (params.narrow_width <= 0. || inner.empty())
        return;
    // An opening whose miters restore the corners, but for the tips sharper than the transition angle.
    const float  r           = float(scale_(0.5 * params.narrow_width));
    const double miter_limit = 1. / std::sin(0.5 * Geometry::deg2rad(params.transition_angle));
    Polygons     wide        = offset(offset_ex(inner, - r, jtRound, scaled<double>(0.001)), r, jtMiter, miter_limit);
    append(wide, offset(wall_less, float(scale_(params.narrow_width))));
    // Without films of rounding errors along the edges, and scraps too small for a bead.
    ExPolygons   narrow      = opening_ex(diff_ex(inner, wide), scaled<float>(0.005));
    const double min_area    = sqr(scale_(params.min_band_width));
    narrow.erase(std::remove_if(narrow.begin(), narrow.end(), [min_area](const ExPolygon &expoly) { return expoly.area() < min_area; }), narrow.end());
    if (! narrow.empty())
        inner = diff_ex(inner, offset(narrow, float(SCALED_EPSILON)));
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
    // The contour edges at t = 0.
    Polylines wall_less;
    for (size_t idx = 0; idx <= resampled.holes.size(); ++ idx) {
        Polygon &poly = idx == 0 ? resampled.contour : resampled.holes[idx - 1];
        poly.points   = resample_polygon(poly.points, spacing);
        const std::vector<WallThicknessSample> samples = thickness(poly.points, vertex_normals(poly.points));
        assert(samples.size() == poly.points.size());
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
        for (size_t i = 0, n = ds.size(); i < n; ++ i)
            if (ds[i] == 0.f && ds[(i + 1) % n] == 0.f)
                wall_less.emplace_back(poly.points[i], poly.points[(i + 1) % n]);
    }

    // Base thickness everywhere: the stock walls are the right answer.
    if (all_base)
        return std::nullopt;

    // Where the island is narrower than 2t the offset vanishes, so the band takes the whole island
    // there. Where t = 0 the offset runs along the resampled contour, so the band below is empty there.
    WallBand out;
    out.inner = variable_offset_inner_ex(resampled, deltas);
    remove_narrow_inner(out.inner, wall_less, params);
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

// Where a modifier tapers the walls of a height range.
struct TaperHost
{
    const ModelVolume *modifier;
    const ModelVolume *part;
    // The volume whose outline has the walls: the part, or a modifier with walls of its own in it.
    const ModelVolume *host;

    bool operator<(const TaperHost &rhs) const { return std::tie(modifier, part, host) < std::tie(rhs.modifier, rhs.part, rhs.host); }
};

// The regions that share walls tapered from the wall count of `key` in each height range, for the host's walls: those of the
// host there, if they have that count, and painted copies of them, which have walls of their own.
std::vector<WallTaperRegion> taper_regions(const PrintObject &object, const TaperHost &taper, const TaperKey &key)
{
    std::vector<WallTaperRegion> out;
    for (const PrintObjectRegions::LayerRangeRegions &range : object.shared_regions()->layer_ranges) {
        // By print_object_region_id().
        std::vector<char> shares(object.num_printing_regions(), 0);
        for (size_t i = 0; i < range.volume_regions.size(); ++ i) {
            const PrintObjectRegions::VolumeRegion &host = range.volume_regions[i];
            // Extra walls rule the taper out where the modifier is, see decide_tapers(), and where only its taper reaches.
            if (host.model_volume != taper.host || range.volume_regions[range.part_of(int(i))].model_volume != taper.part ||
                host.region->wall_group_loops() != key.wall_root || host.region->taper_key().apart != key.apart ||
                alternates_extra_wall(host.region->config()) || adds_walls_on_overhangs(host.region->config()))
                continue;
            for (size_t id = 0; id < shares.size(); ++ id) {
                const PrintRegion &region = object.printing_region(id);
                if (region.gradient_volume_id() == host.region->gradient_volume_id() && Layer::is_perimeter_compatible(*object.print(), *host.region, region))
                    shares[id] = 1;
            }
        }
        for (const PrintObjectRegions::PaintedRegion &painted : range.painted_regions)
            if (shares[range.volume_regions[painted.parent].region->print_object_region_id()])
                shares[painted.region->print_object_region_id()] = 1;
        for (const PrintObjectRegions::FuzzySkinPaintedRegion &painted : range.fuzzy_skin_painted_regions)
            if (shares[painted.parent_print_object_region_id(range)])
                shares[painted.region->print_object_region_id()] = 1;
        for (size_t id = 0; id < shares.size(); ++ id)
            if (shares[id])
                out.push_back({ int(id), range.layer_height_range.first, range.layer_height_range.second });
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

// Adds the cases of volumes within reach of the taper that cut its walls. The reach is a box around the zone, and so are
// the cuts, so a cut near the taper that it does not quite reach is reported as well.
void find_cuts(const PrintObject &object, const TaperHost &taper, const WallTaperZone &zone, const BoundingBoxf3 &reach, std::set<WallTaperCut> &cuts)
{
    BoundingBoxf3 part_box = bounding_box(sliced_volume_mesh(object, *taper.part));
    // Touching boxes do not count.
    auto within_reach = [&reach, &part_box](const BoundingBoxf3 &box) {
        return ((reach.max.cwiseMin(part_box.max).cwiseMin(box.max) - reach.min.cwiseMax(part_box.min).cwiseMax(box.min)).array() > EPSILON).all();
    };
    auto shares_walls = [&zone](const PrintRegion &region, const t_layer_height_range &range) {
        return std::any_of(zone.regions.begin(), zone.regions.end(), [&](const WallTaperRegion &r) {
            return r.region == region.print_object_region_id() && r.z_min == range.first; });
    };
    auto has_slices_within_reach = [&](const PrintRegion &region, const t_layer_height_range &range) {
        return std::any_of(object.layers().begin(), object.layers().end(), [&](const Layer *layer) {
            if (layer->slice_z < range.first || layer->slice_z >= range.second || layer->slice_z < reach.min.z() || layer->slice_z > reach.max.z())
                return false;
            const BoundingBox box = get_extents(layer->get_region(region.print_object_region_id())->slices.surfaces);
            return box.defined && within_reach(BoundingBoxf3(to_3d(unscaled(box.min), layer->slice_z - layer->height), to_3d(unscaled(box.max), layer->slice_z + layer->height)));
        });
    };
    for (const PrintObjectRegions::LayerRangeRegions &range : object.shared_regions()->layer_ranges)
        for (size_t i = 0; i < range.volume_regions.size(); ++ i) {
            const PrintObjectRegions::VolumeRegion &cut = range.volume_regions[i];
            if (cut.model_volume->is_negative_volume()) {
                if (within_reach(bounding_box(sliced_volume_mesh(object, *cut.model_volume))))
                    cuts.insert({ taper.modifier, true });
            } else if (cut.parent >= 0 && range.volume_regions[range.part_of(int(i))].model_volume == taper.part &&
                       shares_walls(*range.volume_regions[cut.parent].region, range.layer_height_range) &&
                       ! shares_walls(*cut.region, range.layer_height_range) && has_slices_within_reach(*cut.region, range.layer_height_range))
                cuts.insert({ taper.modifier, false });
        }
}

} // namespace

std::shared_ptr<const WallThicknessField> build_wall_thickness_field(const PrintObject &object, std::set<WallTaperCut> *cuts)
{
    // One zone per modifier, part and volume whose walls the modifier shares. A modifier nested in another one has a region
    // over the outer modifier's and one over the part's; both share the same walls, and the latter comes later and wins, so
    // its base is the part's walls. The zones are the same in every height range, see decide_tapers() in PrintApply.cpp.
    std::map<TaperHost, const PrintRegion*> modifier_regions;
    const PrintRegion                      *part_region = nullptr;
    for (const PrintObjectRegions::LayerRangeRegions &range : object.shared_regions()->layer_ranges)
        for (size_t i = 0; i < range.volume_regions.size(); ++ i) {
            const PrintObjectRegions::VolumeRegion &modifier = range.volume_regions[i];
            if (modifier.region == nullptr || ! modifier.region->has_wall_taper() || modifier.region->config().wall_loops == modifier.region->taper_key().wall_base)
                continue;
            const PrintObjectRegions::VolumeRegion &part = range.volume_regions[range.part_of(int(i))];
            if (part_region == nullptr)
                part_region = part.region;
            modifier_regions[{ modifier.model_volume, part.model_volume, range.volume_regions[range.wall_host(int(i))].model_volume }] = modifier.region;
        }
    if (modifier_regions.empty())
        return nullptr;

    std::vector<const ModelVolume*>   parts;
    std::vector<indexed_triangle_set> part_meshes;
    std::vector<TaperHost>            tapers;
    std::vector<WallTaperZone>        zones;
    for (const auto &[taper, region] : modifier_regions) {
        const auto it_part = std::find(parts.begin(), parts.end(), taper.part);
        WallTaperZone zone;
        zone.mesh            = sliced_volume_mesh(object, *taper.modifier);
        zone.part            = size_t(it_part - parts.begin());
        zone.base_wall_loops = region->taper_key().wall_base;
        zone.wall_loops      = region->config().wall_loops.value;
        zone.taper_ratio     = region->config().wall_transition_taper_ratio.value;
        zone.regions         = taper_regions(object, taper, region->taper_key());
        if (it_part == parts.end()) {
            parts.emplace_back(taper.part);
            part_meshes.emplace_back(sliced_volume_mesh(object, *taper.part));
        }
        tapers.emplace_back(taper);
        zones.emplace_back(std::move(zone));
    }

    // TODO: the distance is measured on the part's own mesh, so the walls around holes cut by negative volumes, a valid use that
    // is not handled yet, and around modifiers with walls of their own keep the part's wall count, also inside the zone. To
    // handle them, measure on the part minus the volumes cut from its wall group. Until then they are reported in `cuts`.
    const PrintObjectConfig &config = object.config();
    WallThicknessFieldParams params;
    // The thicknesses are multiples of the spacing of the inner walls, as Arachne lays them.
    params.bead_width = part_region->flow(object, frPerimeter, config.layer_height.value).spacing();
    // A contour lies off its part's surface by the largest of: elephant foot compensation and XY compensation,
    // which move it in or out, and half a layer, the slice plane's distance from the layer's top or bottom on
    // a slope. at_contour() looks it up another contour_offset_fraction * w outside on top of that.
    params.surface_tolerance = WallThicknessField::contour_offset_fraction * params.bead_width +
        std::max({ config.elefant_foot_compensation.value, std::abs(config.xy_contour_compensation.value),
                   std::abs(config.xy_hole_compensation.value), 0.5 * object_max_layer_height(object) });
    std::shared_ptr<const WallThicknessField> field = WallThicknessField::build(part_meshes, zones, params);
    if (field && cuts != nullptr)
        for (size_t i = 0; i < zones.size(); ++ i)
            if (const std::optional<BoundingBoxf3> reach = field->reach(i); reach)
                find_cuts(object, tapers[i], zones[i], *reach, *cuts);
    return field;
}

std::optional<WallBandPaths> wall_band_paths(const PerimeterGenerator &generator, const ExPolygons &island,
                                             const Arachne::WallToolPathsParams &params, bool one_wall)
{
    const WallThicknessField *field = generator.wall_thickness_field;
    if (field == nullptr || island.empty())
        return std::nullopt;
    const PrintRegionConfig &config = *generator.config;
    // Only one wall on first layer keeps its one wall. It acts only with a bottom shell, as in process_arachne().
    if (config.only_one_wall_first_layer && config.bottom_shell_layers.value > 0 && generator.layer_id == generator.object_config->raft_layers)
        return std::nullopt;
    // The regions sharing the island's walls, all of them in a zone's regions or none.
    const PrintRegion &group  = generator.compatible_regions->front()->region();
    const int          region = group.print_object_region_id();
    const BoundingBox extents = get_extents(island);
    // A box needs some height to be defined: the layer's.
    if (! field->may_affect(BoundingBoxf3(Vec3d(unscaled(extents.min.x()), unscaled(extents.min.y()), generator.slice_z - 0.5 * generator.layer_height),
                                          Vec3d(unscaled(extents.max.x()), unscaled(extents.max.y()), generator.slice_z + 0.5 * generator.layer_height)), region, generator.slice_z))
        return std::nullopt;

    // The field's thicknesses are multiples of its bead width, the band's of the layer's.
    const double w            = field->bead_width();
    const double layer_w      = generator.perimeter_flow.spacing();
    const double to_layer     = layer_w / w;
    // Where no zone reaches the group has the walls it shares, also where a modifier covers the whole cross-section.
    const double default_base = group.wall_group_loops() * w;
    // The thickest walls the layer takes.
    const double max_thickness = one_wall ? w : std::numeric_limits<double>::max();
    // Brick bond: the taper moves by a quarter of a drop spacing towards the zone on even layers, away on odd ones.
    const double shift = generator.layer_id % 2 == 0 ? 0.25 : -0.25;
    const WallThicknessSampler sampler = [&](const Points &points, const std::vector<Vec2d> &normals) {
        std::vector<Vec2d> unscaled_points;
        unscaled_points.reserve(points.size());
        for (const Point &point : points)
            unscaled_points.emplace_back(unscaled(point));
        std::vector<WallThicknessSample> out;
        out.reserve(points.size());
        for (const WallThickness &t : field->at_contour(unscaled_points, normals, generator.slice_z, shift, default_base, region))
            out.push_back({ std::min(t.thickness, max_thickness) * to_layer, std::min(t.base, max_thickness) * to_layer });
        return out;
    };
    WallBandParams band_params = WallBandParams::for_bead_width(layer_w, std::max(params.min_bead_width, params.min_feature_size));
    band_params.transition_angle = params.wall_transition_angle;

    bool       has_band = false;
    ExPolygons band, inner;
    for (const ExPolygon &piece : island)
        if (std::optional<WallBand> piece_band = build_wall_band(piece, sampler, band_params)) {
            has_band = true;
            append(band, std::move(piece_band->band));
            append(inner, std::move(piece_band->inner));
        } else {
            // A piece at its base thickness takes the same walls, so that one wall count fits all pieces.
            ExPolygons piece_inner = offset_ex(piece, - float(scale_(std::min(default_base, max_thickness) * to_layer)));
            if (default_base > 0.)
                remove_narrow_inner(piece_inner, {}, band_params);
            append(band, diff_ex(piece, piece_inner));
            append(inner, std::move(piece_inner));
        }
    if (! has_band)
        return std::nullopt;

    WallBandPaths out;
    out.outline     = to_polygons(band);
    // A single wall widens in a rib too narrow for infill instead of taking a wall between its two sides.
    out.loop_number = one_wall ? 0 : std::max<int>(int(std::lround(field->max_thickness() / w)), config.wall_loops.value);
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
