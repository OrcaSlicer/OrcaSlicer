#include "OrganicToolpaths.hpp"
#include "BeltFloorContext.hpp"
#include "SupportCommon.hpp"
#include "SupportLayer.hpp"
#include "SupportParameters.hpp"
#include "TreeSupportCommon.hpp"
#include "../AABBTreeIndirect.hpp"
#include "../AABBTreeLines.hpp"
#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../ExtrusionEntity.hpp"
#include "../ExtrusionEntityCollection.hpp"
#include "../Fill/FillBase.hpp"
#include "../FilamentMixer.hpp"
#include "../GCode/ToolOrdering.hpp"
#include "../I18N.hpp"
#include "../LocalesUtils.hpp"
#include "../MultiNozzleUtils.hpp"
#include "../Model.hpp"
#include "../ParallelForFirstError.hpp"
#include "../Flow.hpp"
#include "../Geometry.hpp"
#include "../Geometry/MedialAxis.hpp"
#include "../Layer.hpp"
#include "../Line.hpp"
#include "../Point.hpp"
#include "../Polygon.hpp"
#include "../Polyline.hpp"
#include "../Print.hpp"
#include "../PrintBase.hpp"
#include "../PrintConfig.hpp"
#include "../Slicing.hpp"
#include "../Surface.hpp"
#include "../VariableWidth.hpp"
#include "../libslic3r.h"
#include "../format.hpp"

#include <clipper2/clipper.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_for_each.h>
#include <tbb/parallel_invoke.h>
#include <tbb/partitioner.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

static float bead_reach_offset(double width);
static bool  flat_support(const PrintObjectConfig &config, const ExtrusionPath &path);
static double free_span(const PrintObjectConfig &config, coord_t base_span, double width);
static void  throw_if_canceled(const PrintObject &object);

// As narrow as a layer of the support may print a bead: Arachne does not print the spiral of a solid part narrower than
// 0.85 of the nozzle, see organic_extrude_solid_fill() and FillSpiralInset.
static double narrowest_bead(const PrintObject &object, const SupportParameters &support_params)
{
    const auto &nozzles = object.print()->config().nozzle_diameter.values;
    return std::min(double(support_params.support_material_flow.scaled_width()),
        scaled<double>(0.85 * *std::min_element(nozzles.begin(), nozzles.end())));
}

// The gap between the beads of the first layer.
static double first_layer_gap(const Flow &flow, const double density)
{
    return double(flow.scaled_spacing()) / density - double(flow.scaled_width());
}

// Reserve dense feet in a sparse flange so trees cannot fall between its lines.
// A solid flange already holds them; partitioning it would add internal ring perimeters.
// A lone foot starts no tree: it holds what the layer above prints over the inside of a body. It is reserved only where
// the first layer would leave some of that over nothing: where a bead within the cover of a lone foot, the farthest a
// load is held from a tip (reach under a roof, a line and a half under a tree, see
// organic_grow_trees_inside_hollow_bodies()), may lie farther than half its width from a bead printed, see
// bead_reach(). The bead is as narrow as the layer above may print one, see narrowest_bead(). A reserved foot prints
// the bead of a loop half a line inside its outline and lines that end within the area its fill leaves them, see
// fill_expolygons_with_sheath_generate_paths() and FillRectilinear: a line long enough to print passes
// through every disc in that area a little wider than a spacing, so the loop and the reach of such discs surely hold,
// and the paths of the pads decide elsewhere. Paths too short to print hold nothing. Each island is checked by what it
// prints alone, a part of what the layer prints, and by the paths the layer prints beside the flange, its interfaces,
// which hold as its lines do: a strip of the flange between the beads of a roof, too narrow for a line of its own, is
// held by those beads where they run along it. Only the feet reserved on an island, lone feet or the feet of trees,
// change what it is checked by. Of its lone feet, the part within their cover of a place over nothing is reserved, or a
// whole foot where some of that part is too narrow to print or none of the foot is left there, and the layer is filled
// again and checked again over the cover of every lone foot. The last round, or one that would reserve nothing more,
// refills every island with a place still over nothing with all its lone feet reserved, and reserves the rest of every
// lone foot whose cover reaches an island refilled, its own island refilled in turn: a load the trees took as held by
// that foot across the gap between the islands is held by it again, as when every lone foot was reserved. Lines more
// than a line and that bead apart leave the middle of the gaps between them farther than half the bead from any, so all
// are reserved.
// The foot of a tree holds the tree above it, which may lean or merge a little beyond it, and what the trees took it
// to hold as they took a lone foot to, see organic_grow_trees_inside_hollow_bodies(): what lies within its cover.
// Closer lines check that cover too: a foot of a tree with a place there over nothing is reserved whole, as among
// lines farther apart, and the check starts again, the lone feet checked beside every foot of a tree reserved as at
// first. The feet of the trees never reserve a lone foot. Those on an island refilled in the last round are reserved
// too, as what the lone feet reserved there take from its flange is not checked again. After a few starts every foot
// of a tree is reserved.
void organic_fill_first_layer(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Polygons &feet, const Polygons &lone_feet,
    Fill *filler, float density, ExtrusionRole role, const Flow &flow, const SupportParameters &support_params,
    const PrintObject &object, const ExtrusionEntitiesPtr &beside)
{
    const Polygons trees = density < 1.f ? intersection(polygons, feet) : Polygons();
    const Polygons lone  = density < 1.f ? diff(intersection(polygons, lone_feet), trees) : Polygons();
    Polygons       pads;
    const auto fill_flange = [&](ExtrusionEntitiesPtr &out) {
        fill_expolygons_with_sheath_generate_paths(out, pads.empty() ? polygons : diff(polygons, pads), filler, density,
            role, flow, support_params, true, true);
    };
    // The pads are filled solid, which FillSupportBase, filling the first layer of a raft with a sparse interface, does
    // not do: they take lines as on the bed.
    std::unique_ptr<Fill> lines(Fill::new_from_type(ipRectilinear));
    lines->angle           = filler->angle;
    lines->spacing         = filler->spacing;
    lines->link_max_length = filler->link_max_length;
    lines->set_bounding_box(filler->bounding_box);
    const auto fill_pads = [&](ExtrusionEntitiesPtr &out) {
        if (! pads.empty())
            fill_expolygons_with_sheath_generate_paths(out, pads, lines.get(), 1.f, role, flow, support_params, true,
                true);
    };
    const coord_t width   = support_params.support_material_flow.scaled_width();
    const double  bead    = narrowest_bead(object, support_params);
    if (first_layer_gap(flow, density) > bead) {
        pads = lone.empty() ? trees : union_(trees, lone);
    } else if (! trees.empty() || ! lone.empty()) {
        const float  cover      = float(std::max(0.5 * double(organic_base_span(object) + width), 1.5 * double(width)));
        const float  printable  = 0.5f * float(flow.scaled_width());
        const float  reach_bead = bead_reach_offset(bead);
        const double tolerance  = scaled<double>(0.005);
        const auto   solid      = [tolerance](ExPolygons pieces) {
            pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [tolerance](const ExPolygon &piece) {
                return offset(piece, - float(tolerance)).empty(); }), pieces.end());
            return pieces;
        };
        // Where the axis of a bead surely touches what the reserved feet print: within reach of the bead of a loop as it is
        // printed, its seam clipped and a dot left out, or of a line through a disc where the fill lets lines end, wide
        // enough for a line within half a spacing of its centre to run across it no shorter than a dot.
        const double spacing      = double(flow.scaled_spacing());
        const float  edge         = printable + reach_bead;
        const double dot          = 0.25 * std::min(double(flow.scaled_width()), double(width));
        const auto   pads_holding = [&](const Polygons &here) {
            const ExPolygons outlines = closing_ex(here, float(SCALED_EPSILON), float(SCALED_EPSILON) + printable);
            Polylines        loops;
            for (const ExPolygon &outline : outlines)
                for (Polyline &loop : draw_perimeters(outline, 0.15 * spacing))
                    if (loop.length() >= dot)
                        loops.emplace_back(std::move(loop));
            Polygons       held = offset(loops, edge, jtRound, tolerance, etOpenRound);
            const Polygons ends = offset(offset(to_polygons(outlines), - float(0.4 * spacing)), - float(0.5 * spacing));
            append(held, offset(offset(ends, - float(0.5 * std::hypot(spacing, dot)), jtRound, tolerance), edge - float(0.5 * spacing),
                jtRound, tolerance));
            return held;
        };
        const ExPolygons         islands = closing_ex(polygons, float(SCALED_EPSILON));
        std::vector<BoundingBox> island_boxes;
        for (const ExPolygon &island : islands)
            island_boxes.emplace_back(get_extents(island.contour));
        // The island of a point, of each lone foot, and the cover of every lone foot, island by island.
        const auto island_of = [&](const Point &point) {
            for (size_t n = 0; n < islands.size(); ++ n)
                if (island_boxes[n].contains(point) && islands[n].contains(point))
                    return n;
            return islands.size();
        };
        // A foot lies on one island, though a point of its outline cut along that of the island may round off it.
        const auto island_of_foot = [&](const ExPolygon &foot) {
            for (const Point &point : foot.contour.points)
                if (const size_t n = island_of(point); n < islands.size())
                    return n;
            const BoundingBox box = get_extents(foot.contour);
            for (size_t n = 0; n < islands.size(); ++ n)
                if (island_boxes[n].overlap(box) && ! intersection(to_polygons(foot), to_polygons(islands[n])).empty())
                    return n;
            return islands.size();
        };
        const ExPolygons                 lone_all = solid(union_ex(lone));
        std::vector<std::vector<size_t>> island_feet(islands.size());
        std::vector<size_t>              foot_island(lone_all.size());
        std::vector<std::vector<size_t>> reaches(lone_all.size());
        NearPolygons                     zones_near;
        for (size_t k = 0; k < lone_all.size(); ++ k) {
            throw_if_canceled(object);
            foot_island[k] = island_of_foot(lone_all[k]);
            if (foot_island[k] < islands.size()) {
                island_feet[foot_island[k]].push_back(k);
                reaches[k].push_back(foot_island[k]);
            }
            const Polygons    zone = offset(to_polygons(lone_all[k]), cover, jtRound, tolerance);
            const BoundingBox box  = get_extents(zone);
            for (size_t n = 0; n < islands.size(); ++ n)
                if (n != foot_island[k] && island_boxes[n].overlap(box) &&
                    ! intersection(zone,
                        ClipperUtils::clip_clipper_polygons_with_subject_bbox(islands[n], box)).empty())
                    reaches[k].push_back(n);
            zones_near.append(zone);
        }
        std::vector<Polygons> zones(islands.size());
        for (size_t n = 0; n < islands.size(); ++ n)
            if (const Polygons zone = zones_near.around({ island_boxes[n] }); ! zone.empty())
                zones[n] = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(zone, island_boxes[n].inflated(SCALED_EPSILON)),
                    to_polygons(islands[n]));
        // The feet of the trees, the cover of each on its island, and those reserved: one on no island is.
        const ExPolygons                 tree_all = solid(union_ex(trees));
        std::vector<size_t>              tree_island(tree_all.size());
        std::vector<std::vector<size_t>> island_trees(islands.size());
        std::vector<Polygons>            tree_covers(tree_all.size());
        std::vector<bool>                tree_reserved(tree_all.size(), false);
        for (size_t t = 0; t < tree_all.size(); ++ t) {
            throw_if_canceled(object);
            tree_island[t] = island_of_foot(tree_all[t]);
            if (tree_island[t] < islands.size()) {
                island_trees[tree_island[t]].push_back(t);
                const Polygons tree_cover = offset(to_polygons(tree_all[t]), cover, jtRound, tolerance);
                tree_covers[t] = intersection(tree_cover, ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                    islands[tree_island[t]], get_extents(tree_cover).inflated(SCALED_EPSILON)));
            } else
                tree_reserved[t] = true;
        }
        // The axes of the paths printed beside the flange, by width, but of those that print nothing or are too short
        // to print, see organic_remove_dots().
        std::map<float, Polylines> beside_axes;
        for (const ExtrusionEntity *entity : beside)
            for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
                if (path.polyline.size() >= 2 && flat_support(object.config(), path) &&
                    path.length() >= 0.25 * std::min(double(scale_(path.width)), double(width)))
                    beside_axes[path.width].emplace_back(path.as_polyline());
            });
        // Where the axis of a bead touches them: grown once, as a roof loop beside the flange may go round many islands
        // and the check goes over each island again in each round.
        NearPolygons beside_reach;
        for (const auto &[path_width, paths] : beside_axes)
            beside_reach.append(
                offset(paths, float(0.5 * scale_(path_width)) + reach_bead, jtRound, tolerance, etOpenRound));
        // The check starts with the feet of the trees reserved as pads and the cover of the others to check, island by
        // island, and every lone foot left; after a few starts with every foot of a tree reserved.
        Polygons              left;
        std::vector<Polygons> tree_zones;
        int                   starts = 0;
        const auto            start  = [&]() {
            if (++ starts > 3)
                std::fill(tree_reserved.begin(), tree_reserved.end(), true);
            pads.clear();
            tree_zones.assign(islands.size(), Polygons());
            for (size_t t = 0; t < tree_all.size(); ++ t)
                if (tree_reserved[t])
                    append(pads, to_polygons(tree_all[t]));
                else
                    append(tree_zones[tree_island[t]], tree_covers[t]);
            pads = union_(pads);
            left = to_polygons(lone_all);
        };
        start();
        for (int round = 0;; ++ round) {
            throw_if_canceled(object);
            ExtrusionEntityCollection flange, reserved;
            fill_flange(flange.entities);
            fill_pads(reserved.entities);
            // The axes printed on each island, by width, but of the paths too short to print, see organic_remove_dots():
            // each expolygon of the flange and of the pads is filled into a collection of its own.
            using Axes = std::vector<std::map<float, Polylines>>;
            const auto by_island = [&](const ExtrusionEntityCollection &printed) {
                Axes axes(islands.size());
                for (const ExtrusionEntity *entity : printed.entities) {
                    size_t n = islands.size();
                    for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
                        if (path.polyline.size() < 2)
                            return;
                        if (n == islands.size())
                            n = island_of(path.first_point());
                        if (n < islands.size() && (! zones[n].empty() || ! tree_zones[n].empty()) &&
                            path.length() >= 0.25 * std::min(double(scale_(path.width)), double(width)))
                            axes[n][path.width].emplace_back(path.as_polyline());
                    });
                }
                return axes;
            };
            const Axes flange_axes = by_island(flange);
            const Axes pad_axes    = by_island(reserved);
            // Where the axis of a bead touches the axes near box.
            const auto reach = [&](const std::map<float, Polylines> &axes, const BoundingBox &box) {
                Polygons held;
                for (const auto &[path_width, paths] : axes) {
                    Polylines near_paths;
                    for (const Polyline &axis : paths)
                        if (get_extents(axis).overlap(box))
                            near_paths.push_back(axis);
                    append(held, offset(near_paths, float(0.5 * scale_(path_width)) + reach_bead, jtRound, tolerance, etOpenRound));
                }
                return held;
            };
            NearPolygons pads_near;
            pads_near.append(pads);
            // The places of a zone on island n over nothing.
            const auto bare_in = [&](const size_t n, const Polygons &zone) {
                const BoundingBox near    = get_extents(zone).inflated(flow.scaled_width() + width);
                Polygons          holding = reach(flange_axes[n], near);
                append(holding, organic_outlines_into_box(beside_reach.around({ near }), near));
                append(holding, pads_holding(intersection(pads_near.around({ near }), to_polygons(islands[n]))));
                ExPolygons bare = solid(diff_ex(zone, holding));
                if (! bare.empty())
                    // The paths of the pads decide where the model of them leaves places over nothing.
                    bare = solid(diff_ex(bare,
                        reach(pad_axes[n], get_extents(bare).inflated(flow.scaled_width() + width))));
                return bare;
            };
            // A foot of a tree with a place within its cover over nothing is reserved, and the check starts again.
            bool tree_marked = false;
            for (size_t n = 0; n < islands.size(); ++ n)
                if (! tree_zones[n].empty()) {
                    throw_if_canceled(object);
                    if (const ExPolygons bare = bare_in(n, tree_zones[n]); ! bare.empty()) {
                        NearPolygons bare_near;
                        bare_near.append(to_polygons(bare));
                        for (const size_t t : island_trees[n])
                            if (! tree_reserved[t]) {
                                const Polygons around = bare_near.around({ get_extents(tree_covers[t]) });
                                if (! around.empty() && ! intersection(tree_covers[t], around).empty())
                                    tree_reserved[t] = tree_marked = true;
                            }
                    }
                }
            if (tree_marked) {
                start();
                round = -1;
                continue;
            }
            std::vector<ExPolygons> bare(islands.size());
            bool                    any_bare = false;
            for (size_t n = 0; n < islands.size(); ++ n)
                if (! left.empty() && ! zones[n].empty()) {
                    throw_if_canceled(object);
                    bare[n]  = bare_in(n, zones[n]);
                    any_bare = any_bare || ! bare[n].empty();
                }
            if (! any_bare) {
                // What was checked is printed.
                append(dst, std::move(flange.entities));
                flange.entities.clear();
                append(dst, std::move(reserved.entities));
                reserved.entities.clear();
                return;
            }
            if (round < 2) {
                Polygons     part;
                NearPolygons left_near;
                left_near.append(left);
                for (size_t n = 0; n < islands.size(); ++ n)
                    if (! bare[n].empty()) {
                        throw_if_canceled(object);
                        // The parts of the lone feet left on the island within their cover of such places, wide enough to
                        // print with the corners the opening cuts off them.
                        const Polygons island = to_polygons(islands[n]);
                        NearPolygons hit_near;
                        for (const ExPolygon &piece : bare[n])
                            hit_near.append(offset(to_polygons(piece), cover, jtRound, tolerance));
                        const Polygons &hit   = hit_near.polygons;
                        const Polygons raw    = intersection(intersection(left_near.around({ island_boxes[n] }), island), hit);
                        Polygons       got    = opening(raw, printable, jtRound, tolerance);
                        got = union_(got, intersection(offset(got, printable, jtRound, tolerance), raw));
                        // A foot with more of its part too narrow to print, or with none of it left near such a place, whole.
                        NearPolygons raw_near;
                        raw_near.append(raw);
                        NearPolygons lost_near;
                        lost_near.append(to_polygons(solid(diff_ex(raw, got))));
                        for (const size_t k : island_feet[n]) {
                            const Polygons    whole = to_polygons(lone_all[k]);
                            const BoundingBox box   = get_extents(lone_all[k].contour);
                            const auto        meets = [&whole, &box](const NearPolygons &near) {
                                const Polygons around = near.around({ box });
                                return ! around.empty() && ! intersection(whole, around).empty();
                            };
                            if (meets(hit_near) && (meets(lost_near) || ! meets(raw_near)))
                                append(got, whole);
                        }
                        append(part, std::move(got));
                    }
                if (! solid(diff_ex(part, pads)).empty()) {
                    left = to_polygons(solid(diff_ex(left, part)));
                    append(pads, std::move(part));
                    pads = union_(pads);
                    continue;
                }
            }
            // Every island with a place still over nothing is refilled, and the rest of every lone foot whose cover reaches
            // an island refilled is reserved, its own island refilled in turn, and so is every foot of a tree on one.
            NearPolygons          left_near;
            left_near.append(left);
            std::vector<Polygons> rest(lone_all.size());
            for (size_t k = 0; k < lone_all.size(); ++ k)
                if (const Polygons near_left = left_near.around({ get_extents(lone_all[k].contour) }); ! near_left.empty())
                    rest[k] = intersection(near_left, to_polygons(lone_all[k]));
            std::vector<bool> refilled(islands.size(), false);
            std::vector<bool> reserve(lone_all.size(), false);
            for (size_t n = 0; n < islands.size(); ++ n)
                refilled[n] = ! bare[n].empty();
            for (bool more = true; more;) {
                more = false;
                for (size_t k = 0; k < lone_all.size(); ++ k)
                    if (! reserve[k] && ! rest[k].empty() &&
                        std::any_of(reaches[k].begin(), reaches[k].end(), [&refilled](size_t n) { return bool(refilled[n]); })) {
                        reserve[k] = true;
                        if (foot_island[k] < islands.size() && ! refilled[foot_island[k]]) {
                            refilled[foot_island[k]] = true;
                            more                     = true;
                        }
                    }
            }
            for (size_t k = 0; k < lone_all.size(); ++ k)
                if (reserve[k])
                    append(pads, std::move(rest[k]));
            for (size_t t = 0; t < tree_all.size(); ++ t)
                if (! tree_reserved[t] && refilled[tree_island[t]])
                    append(pads, to_polygons(tree_all[t]));
            pads = union_(pads);
            break;
        }
    }
    throw_if_canceled(object);
    fill_flange(dst);
    fill_pads(dst);
}

// Loops filling region from its outline in, the first half a line inside it. A loop leaves the middle of the region
// open, which what the layer above prints over it crosses, and the middle moves from layer to layer as a tree leans and
// trees grow into one, as a lattice of tips under a load grows. Where the gap inside the beads of the loops is wider than
// a line, another loop goes round it half a line inside: a bead over a gap no wider than a line touches the beads on both
// sides of it wherever it crosses it, see hanging_parts(). A loop shorter than a line is a dot and is left out. What of
// the gaps the loops leave open goes to open, when given.
static Polylines organic_inward_loops(const Polygons &region, const Flow &flow, ExPolygons *open = nullptr)
{
    const float width = float(flow.scaled_width());
    ExPolygons  parts = closing_ex(region, float(SCALED_EPSILON), float(SCALED_EPSILON) + 0.5f * width);
    // The parts are filled side by side: under a wide roof, the trees of a layer have hundreds.
    struct Filled {
        Polylines  loops;
        ExPolygons open;
    };
    std::vector<Filled> filled(parts.size());
    parallel_for_first_error(parts.size(), 1, [&](const size_t i) {
        Polylines &loops = filled[i].loops;
        for (ExPolygons rings{ std::move(parts[i]) }; ! rings.empty();) {
            ExPolygons inside;
            for (const ExPolygon &ring : rings) {
                Polylines ring_loops = draw_perimeters(ring, 0.15 * flow.scaled_spacing());
                Polygons  beads;
                for (const Polyline &loop : ring_loops)
                    append(beads, organic_bead(loop, width));
                for (ExPolygon &gap : diff_ex(ring, beads)) {
                    ExPolygons ring_in = offset_ex(gap, - 0.5f * width, jtRound, scaled<double>(0.005));
                    // Less what the beads of the loops round the rings inside it cover, half a line round them.
                    if (open != nullptr)
                        append(filled[i].open, ring_in.empty() ? ExPolygons{ std::move(gap) } :
                            diff_ex(gap, offset(ring_in, 0.5f * width, jtRound, scaled<double>(0.005))));
                    append(inside, std::move(ring_in));
                }
                append(loops, std::move(ring_loops));
            }
            rings = std::move(inside);
        }
        loops.erase(std::remove_if(loops.begin(), loops.end(),
            [&flow](const Polyline &loop) { return loop.length() < double(flow.scaled_width()); }), loops.end());
    });
    Polylines loops;
    for (Filled &part : filled) {
        append(loops, std::move(part.loops));
        if (open != nullptr)
            append(*open, std::move(part.open));
    }
    return loops;
}

// The middle of a gap, as the Voronoi diagram of its rounded outline gives it, runs through a point every few microns,
// each with a width of its own: each piece would print as a path of its own, too short for its extrusion to round to
// more than nothing in G-code, which reads as a travel. Of the points closer than length to the last one kept, only the
// last of the middle stays, the widths going by the ends of the segments left.
static ThickPolyline organic_coarse_middle(const ThickPolyline &middle, const coordf_t length)
{
    ThickPolyline out;
    out.endpoints = middle.endpoints;
    out.points.push_back(middle.points.front());
    coordf_t start_width = middle.width.front();
    for (size_t i = 1; i < middle.points.size(); ++ i) {
        const bool last = i + 1 == middle.points.size();
        if ((middle.points[i] - out.points.back()).cast<double>().norm() < length) {
            if (! last)
                continue;
            if (out.points.size() > 1) {
                // The end of the middle moves the end of the segment before it.
                out.points.back() = middle.points[i];
                out.width.back()  = middle.width[2 * i - 1];
                continue;
            }
        }
        out.points.push_back(middle.points[i]);
        out.width.push_back(start_width);
        out.width.push_back(middle.width[2 * i - 1]);
        if (! last)
            start_width = middle.width[2 * i];
    }
    return out;
}

// The same inner loops are needed in the ordinary and raft passes. Cut them against what that pass actually prints and
// splice loops touching a base wall into that wall, preserving the original path's width and flow. A gap the loops
// leave open half a line wide or more prints a bead along its middle.
void organic_generate_inner_tree_paths(ExtrusionEntitiesPtr &dst, const Polygons &trees, const Polygons &printed, const Flow &flow,
    const ExtrusionEntitiesPtr *walls_given)
{
    ExPolygons open;
    Polylines  loops = organic_inward_loops(diff(trees, offset(union_(printed), - 0.25f * float(flow.scaled_width()))),
        flow, &open);
    std::vector<ExtrusionPath*> walls;
    auto add_walls = [&walls](const ExtrusionEntitiesPtr &entities) {
        for (ExtrusionEntity *entity : entities)
            if (auto *path = dynamic_cast<ExtrusionPath*>(entity); path != nullptr && path->role() == ExtrusionRole::erSupportMaterial)
                walls.push_back(path);
    };
    const ExtrusionEntitiesPtr &candidates = walls_given != nullptr ? *walls_given : dst;
    add_walls(candidates);
    for (ExtrusionEntity *entity : candidates)
        if (auto *collection = dynamic_cast<ExtrusionEntityCollection*>(entity))
            add_walls(collection->entities);
    Polylines axes;
    axes.reserve(walls.size());
    for (const ExtrusionPath *wall : walls)
        axes.emplace_back(wall->as_polyline());
    loops = organic_splice_loops_into_walls(axes, std::move(loops), flow.scaled_width());
    for (size_t i = 0; i < walls.size(); ++ i)
        if (axes[i].points != walls[i]->as_polyline().points)
            *walls[i] = ExtrusionPath(Polyline3(std::move(axes[i])), *walls[i]);
    extrusion_entities_append_paths(dst, std::move(loops),
        ExtrusionRole::erSupportMaterial, flow.mm3_per_mm(), flow.width(), flow.height());
    // As the tree leans or grows, the layer above prints a loop along a gap the loops leave open, which touches one
    // side of it only and hangs by more than half its width over a gap half a line wide or more: such a gap prints a
    // bead along its middle, as wide as it is, as a strip of a body narrower than a line does, see
    // organic_body_middles(), the beads of the loops round it being no walls of its own. A narrower gap is left open.
    ExPolygons no_walls;
    for (const ThickPolyline &middle :
         organic_body_middles(to_polygons(std::move(open)), no_walls, flow.scaled_width(), 0.)) {
        // A middle shorter than a line is a dot, as a loop is.
        ThickPolyline coarse = organic_coarse_middle(middle, 0.25 * flow.scaled_width());
        if (coarse.length() < double(flow.scaled_width()))
            continue;
        if (ExtrusionMultiPath bead = thick_polyline_to_multi_path(coarse, ExtrusionRole::erSupportMaterial, flow,
                scaled<float>(0.05), float(SCALED_EPSILON)); ! bead.paths.empty())
            dst.emplace_back(new ExtrusionMultiPath(std::move(bead)));
    }
}

std::vector<SupportGeneratorLayer> organic_interface_layers(const SupportGeneratorLayersPtr &interfaces,
    const SupportGeneratorLayersPtr &top_contacts)
{
    std::vector<SupportGeneratorLayer> result;
    const auto add = [&result](const SupportGeneratorLayer &layer, Polygons &&polygons, const SupporLayerType type) {
        if (polygons.empty())
            return;
        SupportGeneratorLayer &copy = result.emplace_back();
        copy.layer_type = type;
        copy.print_z = layer.print_z;
        copy.bottom_z = layer.bottom_z;
        copy.height = layer.height;
        copy.bridging = layer.bridging;
        copy.polygons = std::move(polygons);
    };
    for (const SupportGeneratorLayer *layer : interfaces)
        if (layer != nullptr) {
            // An interface layer holds the bottom interfaces it took in, and the rest of it is the top interface.
            const bool bottom = layer->bottom_interface_polygons.empty() && layer->layer_type == SupporLayerType::BottomInterface;
            add(*layer, bottom ? Polygons(layer->polygons) : intersection(layer->polygons, layer->bottom_interface_polygons),
                SupporLayerType::BottomInterface);
            if (! bottom)
                add(*layer, diff(layer->polygons, layer->bottom_interface_polygons), SupporLayerType::TopInterface);
        }
    for (const SupportGeneratorLayer *layer : top_contacts)
        if (layer != nullptr)
            add(*layer, Polygons(layer->polygons), SupporLayerType::TopContact);
    return result;
}

// Whether a part of the axis starts or ends at an end of the axis.
static bool at_axis_end(const Polyline &part, const Polyline &axis)
{
    auto is_axis_end = [&axis](const Point &point) { return point == axis.first_point() || point == axis.last_point(); };
    return is_axis_end(part.first_point()) || is_axis_end(part.last_point());
}

// A wall that goes round leaves its seam open by a little, so that its end does not print over its start. Cut
// elsewhere as well, it is an open path through the seam, and the two parts of it that meet there are one piece:
// apart, they leave a gap in the middle of the wall. A seam is left 0.15 spacings open, see draw_perimeters(): ends
// farther apart than a fifth of width are not one, and another path may print the stretch between them. A part cut
// from the axis may come reversed.
static void join_parts_at_seam(Polylines &parts, const Polyline &axis, coord_t width)
{
    if (parts.size() < 2 || (axis.last_point() - axis.first_point()).cast<double>().norm() > 0.2 * double(width))
        return;
    const auto find = [&parts](const Point &point, bool at_end) {
        const auto ends_at = [&point](bool end) {
            return [&point, end](const Polyline &part) {
                return (end ? part.last_point() : part.first_point()) == point;
            };
        };
        const auto it = std::find_if(parts.begin(), parts.end(), ends_at(at_end));
        return it != parts.end() ? it : std::find_if(parts.begin(), parts.end(), ends_at(! at_end));
    };
    const auto tail = find(axis.last_point(), true), head = find(axis.first_point(), false);
    if (tail == parts.end() || head == parts.end() || tail == head)
        return;
    if (tail->last_point() != axis.last_point())
        tail->reverse();
    if (head->first_point() != axis.first_point())
        head->reverse();
    append(tail->points, std::move(head->points));
    parts.erase(head);
}

// Whether a run of the axis of a bead outside what holds it hangs: longer than a line and ending in the air or leaving the
// bead-wide corridor between its bearings, or a straight bridge between bearings longer than the support may span. in_widths
// is its length in the widths of its bead and in_spans in such bridges, and segment_width the width of the bead along a
// segment of it.
template<typename SegmentWidth>
static bool run_hangs(const Polyline &run, const Polyline &axis, const bool closed, const double in_widths, const double in_spans,
    const SegmentWidth &segment_width)
{
    // Added up segment by segment in the order the run goes, in_widths and in_spans differ in their last digits from one way
    // along it to the other: a run as long as a width or a span is no longer than it either way.
    constexpr double rounding = 1e-9;
    if (in_widths <= 1. + rounding)
        return false;
    const Line span(run.first_point(), run.last_point());
    // The distance to the span is convex along a segment, so a segment leaves the corridor of its own width at an end if at all.
    bool       bent = false;
    for (size_t i = 0; i + 1 < run.size() && ! bent; ++ i)
        bent = std::max(span.distance_to(run.points[i]), span.distance_to(run.points[i + 1])) > segment_width(i) + scale_(.01);
    return bent || in_spans > 1. + rounding || (! closed && at_axis_end(run, axis));
}

// The runs of an axis of a bead width wide outside reachable that hang.
static Polylines hanging_parts(const Polyline &axis, const double width, const Polygons &reachable, const double max_span)
{
    const bool closed = axis.first_point().distance_to(axis.last_point()) <= width;
    // Only what is reachable near the axis: the whole of a large layer clipped against each axis on its own took most
    // of the time of the checks of the layer. The cut, see organic_outlines_into_box(), drops only points out of a box
    // around the axis a bead wider than it, with their neighbours out of it on the same side, and leaves out the
    // outlines that lie all out of the box: each point of the box lies in what is reachable or not as before, and
    // nothing is rounded.
    const Polygons near = organic_outlines_into_box(reachable, get_extents(axis).inflated(coord_t(std::ceil(width))));
    Polylines  parts;
    if (closed) {
        Points loop = axis.points;
        if (axis.is_closed())
            loop.pop_back();
        // Closed clipping rejoins pieces split at the source seam.
        parts = diff_pl(Polygons{ Polygon(std::move(loop)) }, near);
    } else
        parts = diff_pl(Polylines{ axis }, near);
    parts.erase(std::remove_if(parts.begin(), parts.end(),
        [&](const Polyline &part) {
            const double length = part.length();
            return ! run_hangs(part, axis, closed, length / width, length / max_span, [width](size_t) { return width; });
        }), parts.end());
    return parts;
}

// A path of a bead printed in several paths.
struct BeadPiece {
    Polyline axis;
    coord_t  width;
    bool     held = false; // Whether all of it is known to be held, see AxesOutsideReach::left_by().
};

// A run outside what holds a bead of several paths, with the width of the path of each of its segments.
struct BeadRun {
    Polyline             axis;
    std::vector<coord_t> widths;
};

// The parts of the seam from a to b of a bead closed on itself that footing leaves free. Only the round caps of its ends,
// width_a and width_b wide, lie over it: a point of it is held where the cross-section of the caps there meets footing.
static Polylines free_seam_parts(const Point &a, const Point &b, const coord_t width_a, const coord_t width_b, const Polygons &footing)
{
    const Vec2d  from   = a.cast<double>();
    const Vec2d  along  = (b - a).cast<double>();
    const double length = along.norm();
    const Vec2d  dir    = along / length;
    const Vec2d  across = Vec2d(- dir.y(), dir.x()) * double(std::max(width_a, width_b));
    Polygon      cap_a  = make_circle(0.5 * double(width_a), double(SCALED_EPSILON));
    Polygon      cap_b  = make_circle(0.5 * double(width_b), double(SCALED_EPSILON));
    cap_a.translate(a);
    cap_b.translate(b);
    const auto point_at = [&](const Vec2d &p) { return Point(coord_t(std::round(p.x())), coord_t(std::round(p.y()))); };
    Polygon    slab({ point_at(from + across), point_at(from + along + across), point_at(from + along - across), point_at(from - across) });
    slab.make_counter_clockwise();
    // The stretches of the seam over which the caps meet footing.
    std::vector<std::pair<double, double>> held;
    for (const Polygon &contact : intersection(intersection(union_(Polygons{ cap_a, cap_b }), Polygons{ slab }), footing)) {
        double low = length, high = 0.;
        for (const Point &p : contact.points) {
            const double t = std::clamp((p.cast<double>() - from).dot(dir), 0., length);
            low  = std::min(low, t);
            high = std::max(high, t);
        }
        held.emplace_back(low, high);
    }
    // Free whole, however short: it joins the free stretches on both sides of it.
    if (held.empty())
        return { Polyline(a, b) };
    std::sort(held.begin(), held.end());
    const auto at = [&](const double t) { return t <= 0. ? a : t >= length ? b : point_at(from + dir * t); };
    Polylines  free;
    double     start = 0.;
    for (const auto &[low, high] : held) {
        if (low > start + double(SCALED_EPSILON))
            free.emplace_back(at(start), at(low));
        start = std::max(start, high);
    }
    if (length > start + double(SCALED_EPSILON))
        free.emplace_back(at(start), at(length));
    return free;
}

// Whether run, of a bead whose whole axis is axis, hangs, see run_hangs(), each of its segments counted against the
// width of its own path. It may be widths long in the air or bent, and as long as max_span(width) straight.
template<typename Span>
static bool bead_run_hangs(const BeadRun &run, const Polyline &axis, const bool closed, const double widths,
    const Span &max_span)
{
    double in_widths = 0., in_spans = 0.;
    for (size_t i = 0; i < run.widths.size(); ++ i) {
        const double length = (run.axis.points[i + 1] - run.axis.points[i]).cast<double>().norm();
        in_widths += length / double(run.widths[i]);
        in_spans  += length / max_span(double(run.widths[i]));
    }
    return run_hangs(run.axis, axis, closed, in_widths / widths, in_spans,
        [&run](const size_t i) { return double(run.widths[i]); });
}

// The runs that hang of a bead of paths of different widths whose whole axis is axis. Each path is held only as far as
// its own width reaches, while a run goes on across the ends of the paths, which are no ends of the bead, each of its
// segments counting against the width of its own path: a short stretch of a wide path lends a narrow end hanging on
// from it nothing. reach(width, path, around) is where a bead width wide stands, as far as around from path.
template<typename Reach, typename Span>
static std::vector<BeadRun> varying_bead_hanging_runs(const std::vector<BeadPiece> &pieces, const Polyline &axis,
    const Reach &reach, const Span &max_span)
{
    // Closed on itself where the round caps of its ends touch.
    const bool             closed = axis.first_point().distance_to(axis.last_point()) <= 0.5 * double(pieces.front().width + pieces.back().width);
    std::vector<BeadRun>   runs;
    BeadRun                tail;
    const auto close_tail = [&] {
        if (! tail.axis.points.empty())
            runs.emplace_back(std::move(tail));
        tail = BeadRun{};
    };
    const auto extend = [](BeadRun &run, const Points &points, const size_t from, const coord_t width) {
        run.axis.points.insert(run.axis.points.end(), points.begin() + from, points.end());
        run.widths.resize(run.axis.points.size() - 1, width);
    };
    const auto touches = [](const Polyline &part, const Point &point) { return part.first_point() == point || part.last_point() == point; };
    // The seam of a bead closed on itself where its ends do not quite meet is a path of its own, as wide as the mean of their
    // widths whichever way the bead runs. Only the caps of the ends lie over it, and it is held where they reach.
    const bool             seam  = closed && axis.last_point() != axis.first_point();
    std::vector<BeadPiece> paths = pieces;
    if (seam)
        paths.push_back(BeadPiece{ Polyline(axis.last_point(), axis.first_point()), (pieces.back().width + pieces.front().width) / 2 });
    for (const BeadPiece &piece : paths) {
        Polylines   parts = seam && &piece == &paths.back() ?
            free_seam_parts(piece.axis.first_point(), piece.axis.last_point(), pieces.back().width, pieces.front().width,
                reach(0, piece.axis, std::max(pieces.back().width, pieces.front().width))) :
            piece.held ? Polylines() : diff_pl(Polylines{ piece.axis }, reach(piece.width, piece.axis, piece.width));
        const Point in = piece.axis.first_point(), out = piece.axis.last_point();
        const auto  next = std::find_if(parts.begin(), parts.end(), [&](const Polyline &part) { return touches(part, in); });
        if (next != parts.end() && ! tail.axis.points.empty() && tail.axis.last_point() == in) {
            Polyline part = std::move(*next);
            parts.erase(next);
            if (part.first_point() != in)
                part.reverse();
            extend(tail, part.points, 1, piece.width);
            if (part.last_point() != out)
                close_tail();
        } else
            close_tail();
        for (Polyline &part : parts)
            if (touches(part, out)) {
                if (part.last_point() != out)
                    part.reverse();
                tail = BeadRun{};
                extend(tail, part.points, 0, piece.width);
            } else
                extend(runs.emplace_back(), part.points, 0, piece.width);
    }
    // The last run of a bead closed on itself, ending where it starts, joins its first.
    if (! tail.axis.points.empty() && closed) {
        const auto first = std::find_if(runs.begin(), runs.end(), [&](const BeadRun &run) { return touches(run.axis, axis.first_point()); });
        if (first != runs.end()) {
            if (first->axis.first_point() != axis.first_point()) {
                first->axis.reverse();
                std::reverse(first->widths.begin(), first->widths.end());
            }
            tail.axis.points.insert(tail.axis.points.end(), first->axis.points.begin() + 1, first->axis.points.end());
            tail.widths.insert(tail.widths.end(), first->widths.begin(), first->widths.end());
            runs.erase(first);
        }
    }
    close_tail();
    runs.erase(std::remove_if(runs.begin(), runs.end(),
        [&](const BeadRun &run) { return ! bead_run_hangs(run, axis, closed, 1., max_span); }), runs.end());
    return runs;
}

// The runs that hang of a bead printed in the paths of pieces, whose whole axis is axis: see hanging_parts() and, of
// paths of different widths, varying_bead_hanging_runs(). reach(width) is where a bead width wide stands, and
// reach_near(width, path, around) that as far as around from path.
template<typename Reach, typename ReachNear, typename Span>
static std::vector<BeadRun> bead_hanging_runs(const std::vector<BeadPiece> &pieces, const Polyline &axis,
    const Reach &reach, const ReachNear &reach_near, const Span &max_span)
{
    const coord_t width = pieces.front().width;
    if (std::any_of(pieces.begin(), pieces.end(), [width](const BeadPiece &piece) { return piece.width != width; }))
        return varying_bead_hanging_runs(pieces, axis, reach_near, max_span);
    std::vector<BeadRun> runs;
    for (Polyline &part : hanging_parts(axis, double(width), reach(width), max_span(double(width)))) {
        const size_t segments = part.size() - 1;
        runs.push_back(BeadRun{ std::move(part), std::vector<coord_t>(segments, width) });
    }
    return runs;
}

// The area a run covers, each stretch of it as wide as the path it lies on, see organic_bead(). The seam of a bead
// closed on itself where its ends do not quite meet, from its last point to its first, prints nothing but the round
// caps of those ends, which the stretches of the run along the paths cover: a stretch along the seam covers nothing of
// its own.
static Polygons run_bead(const BeadRun &run, const std::optional<Line> &seam)
{
    const auto on_seam = [&run, &seam](const size_t i) {
        return seam && seam->distance_to(run.axis.points[i]) <= double(SCALED_EPSILON) &&
            seam->distance_to(run.axis.points[i + 1]) <= double(SCALED_EPSILON);
    };
    Polygons bead;
    for (size_t i = 0; i < run.widths.size();) {
        if (on_seam(i)) {
            ++ i;
            continue;
        }
        size_t next = i + 1;
        while (next < run.widths.size() && run.widths[next] == run.widths[i] && ! on_seam(next))
            ++ next;
        append(bead, organic_bead(Polyline(Points(run.axis.points.begin() + i, run.axis.points.begin() + next + 1)),
            double(run.widths[i])));
        i = next;
    }
    return bead;
}

// Cut the axes along which a bead width wide would cover more than the square of its width twice where they turn back:
// the outline of a gap hardly wider than a bead goes into the gap and back over itself. The turn is the point farthest
// from both ends, whichever of the two ways is the longer one.
static void cut_where_doubling_back(Polylines &axes, const double width)
{
    for (size_t i = 0; i < axes.size();) {
        Points      &points = axes[i].points;
        const double once   = area(organic_bead(axes[i], width));
        const auto   far    = [start = points.front(), end = points.back()](const Point &point) {
            return point.distance_to(start) + point.distance_to(end);
        };
        const auto   turn   = std::max_element(points.begin(), points.end(),
            [&far](const Point &a, const Point &b) { return far(a) < far(b); });
        if ((axes[i].length() + 0.25 * PI * width) * width - once < width * width || turn == points.begin() ||
            std::next(turn) == points.end()) {
            ++ i;
            continue;
        }
        Polyline back(Points(turn, points.end()));
        points.erase(std::next(turn), points.end());
        axes.emplace_back(std::move(back));
    }
}

void organic_anchor_interfaces(const std::vector<SupportLayer*> &layers,
    const std::vector<SupportGeneratorLayer> &interfaces, const SupportParameters &support_params, const bool on_belt)
{
    // An anchor on a roof lies on a bead below where the bead takes more than a third of its width, not where they only
    // touch: its axis runs no farther beside the bead than this share of its width.
    static constexpr double anchor_beside = 0.125;
    struct Load {
        Polyline axis;
        double width;
        // Whether it is an anchor laid on the roof above, which the last pass below leaves out where it hangs.
        bool anchor { false };
        // How far beside a bead below its axis may lie: any other load need only touch it.
        double beside() const { return (anchor ? anchor_beside : 0.5) * width; }
    };
    struct Plane {
        SupportLayer *layer { nullptr };
        std::vector<const SupportGeneratorLayer*> interfaces;
        std::vector<Load> loads;
        // The loads the planes above it carry down to it.
        std::vector<Load> carried;
        // Whether it holds a bottom interface, whose loads go down to the model through all of its paths under them, and
        // where, and whether it holds a roof as well.
        bool     bottom { false };
        Polygons bottom_area;
        bool     roof { false };
        // How many of the last paths of the layer are anchors laid on a roof of it, above the bed.
        size_t   roof_anchors { 0 };
    };
    // The loads of a plane, and what of them hangs over what it prints.
    struct LoadCheck {
        const Plane *plane { nullptr };
        // The beads of the loads, what is printed, and the parts the beads make together.
        Polygons     loaded;
        NearPolygons printed;
        ExPolygons   loads;
        // What hangs of each of the loads touching nothing printed, then of each load, and the box what is printed in
        // decides on it.
        std::vector<Polygons>    hang;
        std::vector<BoundingBox> hang_boxes;

        // The runs of a load hanging over what is printed farther than a load spans between two lines of the pattern,
        // see hanging_parts(): a wall touching a line at a crossing and running on past the outermost one in the air.
        // A load over a bottom interface spans its lines, one over a roof alone the lines of the roof: a load over
        // both, each of its runs the lines of the interface under it. The lines may lie as far apart under an anchor,
        // whose runs start nearer to them.
        Polylines hanging_runs(const Load &load, const Polygons &reach, const SupportParameters &support_params) const
        {
            const double nearer      = load.width - 2. * load.beside();
            const double bottom_span = scale_(support_params.bottom_interface_spacing) + nearer;
            const double roof_span   = scale_(support_params.top_interface_spacing) + nearer;
            if (! plane->roof)
                return hanging_parts(load.axis, load.width, reach, bottom_span);
            if (! plane->bottom || intersection_pl(Polylines{ load.axis }, plane->bottom_area).empty())
                return hanging_parts(load.axis, load.width, reach, roof_span);
            Polylines runs = intersection_pl(hanging_parts(load.axis, load.width, reach, bottom_span),
                plane->bottom_area);
            append(runs, diff_pl(hanging_parts(load.axis, load.width, reach, roof_span), plane->bottom_area));
            return runs;
        }

        // Finds what hangs, of all the loads or of those near a new anchor.
        // Each load is checked against the footing near it only, grown by what its own width reaches: the beads along
        // the middles of narrow bodies are each as wide as it fits, and growing the footing of the whole layer for each
        // of the hundreds of widths on it took minutes. So did checking all the loads again after each of the hundreds
        // of anchors a layer may take: an anchor changes nothing for the loads away from it, and those near it are
        // checked against what is printed near them.
        void check_loads(const SupportParameters &support_params, const std::optional<BoundingBox> &anchor = {})
        {
            const float         grow = float(scaled<double>(0.01));
            const coord_t       far  = coord_t(DefaultMiterLimit * grow) + SCALED_EPSILON;
            std::vector<size_t> checked;
            BoundingBox         box;
            for (size_t i = 0; i < hang.size(); ++ i)
                if (! anchor || hang_boxes[i].overlap(anchor->inflated(far))) {
                    checked.push_back(i);
                    box.merge(hang_boxes[i]);
                }
            if (checked.empty())
                return;
            NearPolygons footing;
            footing.append(offset(anchor ? organic_footing_near_box(printed, box.inflated(far), grow, jtMiter) :
                printed.polygons, grow));
            tbb::parallel_for(size_t(0), checked.size(), [&](const size_t k) {
                throw_if_canceled(*plane->layer->object());
                const size_t       i        = checked[k];
                const BoundingBox &near_box = hang_boxes[i];
                hang[i].clear();
                if (i < loads.size()) {
                    Polygons part = to_polygons(loads[i]);
                    if (intersection(part, organic_outlines_into_box(footing.around({ near_box }), near_box)).empty())
                        hang[i] = std::move(part);
                    return;
                }
                const Load    &load  = plane->loads[i - loads.size()];
                // Every path has a width above nought; a load without one, which no path gives, hangs nowhere.
                if (load.width <= 0.)
                    return;
                const float    delta = float(load.beside());
                const Polygons near  = organic_footing_near_box(footing, near_box, delta, jtRound);
                const Polygons reach = offset(near, delta, jtRound, SCALED_EPSILON);
                for (const Polyline &run : hanging_runs(load, reach, support_params))
                    polygons_append(hang[i], organic_bead(run, load.width));
            });
        }
    };
    std::map<coord_t, Plane> planes;
    for (const SupportGeneratorLayer &interface : interfaces)
        if (! interface.polygons.empty()) {
            auto layer = std::lower_bound(layers.begin(), layers.end(), interface.print_z - EPSILON,
                [](const SupportLayer *layer, double z) { return layer->print_z < z; });
            if (layer != layers.end() && std::abs((*layer)->print_z - interface.print_z) < EPSILON) {
                Plane &plane = planes[scaled<coord_t>((*layer)->print_z)];
                plane.layer = *layer;
                plane.interfaces.push_back(&interface);
                if (interface.layer_type == SupporLayerType::BottomInterface) {
                    plane.bottom = true;
                    append(plane.bottom_area, interface.polygons);
                } else
                    plane.roof = true;
            }
        }
    if (planes.empty())
        return;
    // Float path heights may differ from the layer grid by a few nanometres.
    const auto below = [&](double z) {
        auto plane = planes.lower_bound(scaled<coord_t>(z - EPSILON));
        return plane != planes.end() && std::abs(plane->second.layer->print_z - z) < EPSILON ? plane : planes.end();
    };
    for (const SupportLayer *layer : layers)
        for_each_extrusion_path(layer->support_fills, [&](const ExtrusionPath &path) {
            if (path.role() == ExtrusionRole::erSupportMaterial)
                if (auto plane = below(layer->print_z - path.height); plane != planes.end())
                    plane->second.loads.push_back({path.as_polyline(), scale_(path.width)});
        });
    // The parts of an axis inside the area, clipped against the outlines of it near the axis only: a layer may have
    // thousands of axes.
    const auto parts_inside = [](const Polyline &axis, const Polygons &area) {
        return intersection_pl(Polylines{ axis },
            organic_outlines_into_box(area, get_extents(axis).inflated(SCALED_EPSILON)));
    };
    // The beads along the axes, each found on its own, united.
    using Loads         = std::vector<Load>;
    const auto beads_of = [](const Loads &axes) {
        std::vector<Polygons> beads(axes.size());
        tbb::parallel_for(size_t(0), axes.size(), [&](const size_t i) {
            beads[i] = organic_bead(axes[i].axis, axes[i].width);
        });
        Polygons all;
        for (Polygons &bead : beads)
            polygons_append(all, std::move(bead));
        return union_(all);
    };
    // Leaves out the loads of a plane that lie beside its interfaces, and finds what of the others hangs.
    const auto prepare = [&](Plane &plane) -> LoadCheck {
        // Only the loads over the interfaces of the plane can be anchored on them: the rest stand on what the bodies
        // stand on. Most of a layer of bodies over a roof lies beside it, and so does the material near them.
        if (! plane.loads.empty()) {
            Polygons area;
            for (const SupportGeneratorLayer *interface : plane.interfaces)
                append(area, interface->polygons);
            coord_t widest = 0;
            for (const Load &load : plane.loads)
                widest = std::max(widest, coord_t(load.width));
            const BoundingBox box = get_extents(area).inflated(widest);
            Polygons          near;
            plane.loads.erase(std::remove_if(plane.loads.begin(), plane.loads.end(), [&](const Load &load) {
                if (! get_extents(load.axis).overlap(box))
                    return true;
                if (near.empty())
                    near = offset(area, float(widest));
                return parts_inside(load.axis, near).empty();
            }), plane.loads.end());
        }
        if (plane.loads.empty())
            return {};
        // Most loads stand on the paths printed beneath them, every point of their axis within reach of the axis of the
        // nearest, as check_loads() below finds it: such loads are only carried down.
        bool hanging = false;
        {
            Lines               axes;
            std::vector<double> widths;
            for_each_extrusion_path(plane.layer->support_fills, [&](const ExtrusionPath &path) {
                const Lines lines = path.as_polyline().lines();
                append(axes, lines);
                widths.insert(widths.end(), lines.size(), scale_(path.width));
            });
            const AABBTreeLines::LinesDistancer<Line> below_axes(std::move(axes));
            const double step = scaled<double>(0.05);
            hanging = std::any_of(plane.loads.begin(), plane.loads.end(), [&](const Load &load) {
                const auto held = [&](const Point &point) {
                    const auto [distance, line, nearest] = below_axes.distance_from_lines_extra<false>(point);
                    return line < widths.size() && distance + 2. * SCALED_EPSILON <
                        load.beside() + 0.5 * widths[line] + scaled<double>(0.01);
                };
                if (! held(load.axis.points.front()))
                    return true;
                for (const Line &line : load.axis.lines()) {
                    const size_t samples = size_t(std::ceil(line.length() / step));
                    for (size_t k = 1; k <= samples; ++ k)
                        if (! held(line.a + ((line.b - line.a).cast<double>() * (double(k) / double(samples))).cast<coord_t>()))
                            return true;
                }
                return false;
            });
        }
        LoadCheck   check;
        BoundingBox around;
        check.plane = &plane;
        Loads printed;
        for (const Load &load : plane.loads) {
            const BoundingBox extents = get_extents(load.axis);
            around.merge(BoundingBox(extents.min - Point(1, 1), extents.max + Point(1, 1)));
        }
        // Anchors and the runs they hold lie within a few widths of the loads, and a line spacing.
        around = around.inflated(scaled<coord_t>(2.) +
            scale_(std::max(support_params.bottom_interface_spacing, support_params.top_interface_spacing)));
        if (hanging)
            for_each_extrusion_path(plane.layer->support_fills, [&](const ExtrusionPath &path) {
                if (Polyline axis = path.as_polyline(); get_extents(axis).overlap(around))
                    printed.push_back({ std::move(axis), scale_(path.width) });
            });
        tbb::parallel_invoke(
            [&] {
                if (hanging || plane.bottom)
                    check.loaded = beads_of(plane.loads);
            },
            [&] { check.printed.append(beads_of(printed)); });
        if (! hanging)
            return check;
        check.loads = union_ex(check.loaded);
        check.hang.resize(check.loads.size() + plane.loads.size());
        for (const ExPolygon &part : check.loads)
            check.hang_boxes.emplace_back(get_extents(part).inflated(SCALED_EPSILON));
        for (const Load &load : plane.loads)
            check.hang_boxes.emplace_back(get_extents(load.axis).inflated(load.width + scaled<double>(0.1)));
        check.check_loads(support_params);
        return check;
    };
    // Going down, the anchors of a plane, and the lines of a bottom interface under its loads, become loads of the
    // planes below. A plane they reach is prepared again, and what the others start from is found here side by side.
    struct Prepared {
        Plane            *plane;
        std::vector<Load> loads;
        LoadCheck         check;
    };
    std::vector<Prepared> prepared;
    for (auto it = planes.rbegin(); it != planes.rend(); ++ it)
        prepared.push_back({ &it->second, it->second.loads, {} });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, prepared.size(), 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            throw_if_canceled(*prepared[i].plane->layer->object());
            prepared[i].check = prepare(*prepared[i].plane);
        }
    }, tbb::simple_partitioner());
    auto next = prepared.begin();
    for (auto it = planes.rbegin(); it != planes.rend(); ++ it) {
        Plane &plane = it->second;
        throw_if_canceled(*plane.layer->object());
        Prepared start = std::move(*next ++);
        if (! plane.carried.empty()) {
            plane.loads = std::move(start.loads);
            append(plane.loads, std::move(plane.carried));
            start.check = prepare(plane);
        }
        if (plane.loads.empty())
            continue;
        LoadCheck                      &check      = start.check;
        const Polygons                 &loaded     = check.loaded;
        NearPolygons                   &printed    = check.printed;
        const ExPolygons               &loads      = check.loads;
        std::vector<Polygons>          &hang       = check.hang;
        const std::vector<BoundingBox> &hang_boxes = check.hang_boxes;
        const auto check_loads = [&check, &support_params](const std::optional<BoundingBox> &anchor = {}) {
            check.check_loads(support_params, anchor);
        };
        const auto all_held = [&hang]() {
            return std::all_of(hang.begin(), hang.end(), [](const Polygons &part) { return part.empty(); });
        };
        // What hangs, or what of it comes near the box.
        const auto unheld = [&hang, &hang_boxes](const std::optional<BoundingBox> &box = {}) {
            Polygons parts;
            for (size_t i = 0; i < hang.size(); ++ i)
                if (! hang[i].empty() && (! box || hang_boxes[i].overlap(*box)))
                    append(parts, hang[i]);
            return union_(parts);
        };
        // A new bead is joined with what is printed near it alone.
        const auto print_bead = [&printed](const Polygons &bead) {
            const BoundingBox box = get_extents(bead).inflated(SCALED_EPSILON);
            Polygons          joined = bead;
            NearPolygons      apart;
            for (size_t i = 0; i < printed.polygons.size(); ++ i)
                if (printed.boxes[i].overlap(box))
                    joined.emplace_back(std::move(printed.polygons[i]));
                else {
                    apart.polygons.emplace_back(std::move(printed.polygons[i]));
                    apart.boxes.emplace_back(printed.boxes[i]);
                }
            apart.append(union_(joined));
            printed = std::move(apart);
        };
        const size_t first_anchor = plane.layer->support_fills.entities.size();
        if (! all_held())
            for (const SupportGeneratorLayer *interface : plane.interfaces) {
                // An anchor holds a load of the support over it. On a roof it stands on the support or an interface
                // below and is printed as the support it holds, else it would show as a piece of interface in a wall of
                // a body where the wall runs on over the roof; on a bottom interface it stands on the model, and is
                // printed as the interface. It is laid out for the nozzle of the interface and kept from what that
                // nozzle may not touch, so it is printed as the support only where one extruder prints both.
                const bool          on_model    = interface->layer_type == SupporLayerType::BottomInterface;
                const ExtrusionRole anchor_role = on_model || ! support_params.can_merge_support_regions ?
                    ExtrusionRole::erSupportMaterialInterface : ExtrusionRole::erSupportMaterial;
                const Flow flow = interface->bridging ?
                    Flow::bridging_flow(interface->height, support_params.support_material_bottom_interface_flow.nozzle_diameter()) :
                    support_params.support_material_interface_flow.with_height(float(interface->height));
                // The interface polygons have already been clipped by their material's exclusions, bed and belt.
                // Keep the whole new bead inside them and outside all material already printed on this layer.
                const Polygons legal = offset(interface->polygons, - 0.5 * flow.scaled_width(), jtRound, SCALED_EPSILON);
                // Where no axis of a new bead may run: near one axis, or on the whole layer, which takes longer than
                // the rest of the search and is grown anew only if anchors were printed since.
                const auto grow_printed = [&flow](const Polygons &beads) {
                    return offset(beads, 0.5 * flow.scaled_width(), jtRound, SCALED_EPSILON);
                };
                const auto occupied_near = [&printed, &flow, &grow_printed](const Polyline &axis) {
                    return grow_printed(organic_footing_near_box(printed,
                        get_extents(axis).inflated(flow.scaled_width()), float(0.5 * flow.scaled_width()), jtRound));
                };
                std::optional<NearPolygons> grown;
                const auto occupied = [&printed, &grow_printed, &grown]() -> const NearPolygons& {
                    if (! grown)
                        grown.emplace().append(grow_printed(printed.polygons));
                    return *grown;
                };
                if (std::any_of(plane.loads.begin(), plane.loads.end(),
                        [&](const Load &load) { return load.width + SCALED_EPSILON < flow.scaled_width(); })) {
                    // Plan a group of parallel beads before publishing individual anchors: a wide bead under one
                    // thin stem can otherwise occupy the only space for its neighbour. Accept a group only when
                    // it holds all that hangs: a grid leaving a run of a load hanging stands where an anchor along
                    // the run would go.
                    const Polygons hanging_now = unheld();
                    const Polygons reachable = offset(hanging_now, 1.5 * flow.scaled_width());
                    const BoundingBox box = get_extents(hanging_now);
                    const Point center = box.center();
                    const coord_t pitch = flow.scaled_width() + 2 * SCALED_EPSILON;
                    const Polygons free = diff(legal, occupied().polygons);
                    for (bool vertical : {false, true}) {
                        const coord_t reach = (vertical ? box.size().y() : box.size().x()) / 2 + 2 * flow.scaled_width();
                        const coord_t across = (vertical ? box.size().x() : box.size().y()) / 2 + 2 * flow.scaled_width();
                        Polylines grid;
                        for (coord_t shift = -(across / pitch) * pitch; shift <= across; shift += pitch) {
                            const Point step = vertical ? Point(shift, 0) : Point(0, shift);
                            const Point run = vertical ? Point(0, reach) : Point(reach, 0);
                            grid.emplace_back(Polyline({center + step - run, center + step + run}));
                        }
                        Polygons material = printed.polygons;
                        Polylines anchors;
                        for (Polyline &axis : intersection_pl(intersection_pl(grid, free), reachable))
                            if (axis.length() >= flow.scaled_width() - SCALED_EPSILON) {
                                const Polygons bead = organic_bead(axis, flow.scaled_width());
                                if (intersection(bead, hanging_now).empty() || ! intersection(bead, material).empty())
                                    continue;
                                append(material, bead);
                                anchors.emplace_back(std::move(axis));
                            }
                        // No bead of the grid fits, and what hangs hangs as before.
                        if (anchors.empty())
                            continue;
                        NearPolygons          previous = std::exchange(printed, NearPolygons());
                        std::vector<Polygons> hung     = hang;
                        printed.append(union_(material));
                        check_loads();
                        if (! all_held()) {
                            printed = std::move(previous);
                            hang    = std::move(hung);
                            continue;
                        }
                        extrusion_entities_append_paths(plane.layer->support_fills.entities, std::move(anchors),
                            anchor_role, flow.mm3_per_mm(), flow.width(), flow.height());
                        break;
                    }
                    if (all_held())
                        break;
                }
                // Whether a bead along an axis may reach what hangs now. The others hold nothing, and are left out
                // before they are clipped.
                const auto reaching_unheld = [&unheld, &flow]() {
                    return [boxes = get_extents_vector(unheld()), width = flow.scaled_width()](const Polyline &axis) {
                        const BoundingBox box = get_extents(axis).inflated(width);
                        return std::any_of(boxes.begin(), boxes.end(),
                            [&box](const BoundingBox &part) { return part.overlap(box); });
                    };
                };
                Polylines  axes;
                const auto load_reaches = reaching_unheld();
                for (const Load &load : plane.loads) {
                    if (flow.scaled_width() <= load.width + SCALED_EPSILON ||
                        (load.axis.points.size() == 2 && load.axis.length() >= flow.scaled_width())) {
                        if (load_reaches(load.axis))
                            append(axes, parts_inside(load.axis, legal));
                    } else {
                        // A wider interface nozzle cannot follow a tiny loop without printing over itself.
                        const Point center = get_extents(load.axis).center();
                        const coord_t reach = coord_t(2.5 * flow.scaled_width());
                        for (const Point &direction : {Point(reach, 0), Point(0, reach), Point(reach, reach), Point(reach, -reach)})
                            axes.emplace_back(Polyline({center - direction, center + direction}));
                    }
                }
                const auto add_axes = [&](Polylines candidates) {
                    candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
                        std::not_fn(reaching_unheld())), candidates.end());
                    // Most of the continuations through the many short axes round a point are the same.
                    std::sort(candidates.begin(), candidates.end(),
                        [](const Polyline &a, const Polyline &b) { return a.points < b.points; });
                    candidates.erase(std::unique(candidates.begin(), candidates.end(),
                        [](const Polyline &a, const Polyline &b) { return a.points == b.points; }), candidates.end());
                    struct Candidate {
                        Polyline axis;
                        Polygons bead;
                        // Its farthest point back, the left one of two.
                        Point    back;
                        size_t   contacts;
                    };
                    const ExPolygons unsupported_parts = union_ex(unheld());
                    const std::vector<BoundingBox> part_boxes = get_extents_vector(unsupported_parts);
                    const NearPolygons &taken = occupied();
                    // Each is clipped on its own: the thousands of continuations of a layer cross each other, and
                    // clipping them together did not end in minutes.
                    std::vector<std::vector<Candidate>> found(candidates.size());
                    tbb::parallel_for(size_t(0), candidates.size(), [&](const size_t k) {
                        throw_if_canceled(*plane.layer->object());
                        const BoundingBox near_box = get_extents(candidates[k]).inflated(SCALED_EPSILON);
                        for (Polyline &axis : diff_pl(parts_inside(candidates[k], legal),
                                 organic_outlines_into_box(taken.around({ near_box }), near_box))) {
                            if (axis.length() < flow.scaled_width() - SCALED_EPSILON)
                                continue;
                            Polygons          bead = organic_bead(axis, flow.scaled_width());
                            const BoundingBox box  = get_extents(bead).inflated(SCALED_EPSILON);
                            size_t contacts = 0;
                            for (size_t i = 0; i < unsupported_parts.size(); ++ i)
                                if (part_boxes[i].overlap(box) &&
                                    ! intersection(bead, to_polygons(unsupported_parts[i])).empty())
                                    ++ contacts;
                            if (contacts == 0)
                                continue;
                            const Point back = *std::min_element(axis.points.begin(), axis.points.end(),
                                [](const Point &a, const Point &b) {
                                    return a.y() > b.y() || (a.y() == b.y() && a.x() < b.x());
                                });
                            found[k].push_back({std::move(axis), std::move(bead), back, contacts});
                        }
                    });
                    std::vector<Candidate> ranked;
                    for (std::vector<Candidate> &parts : found)
                        append(ranked, std::move(parts));
                    // A wider interface bead can carry several thin stems. Prefer shared anchors before a local
                    // choice occupies the only legal space for its neighbours, and then go from the back to the front.
                    std::stable_sort(ranked.begin(), ranked.end(), [](const Candidate &a, const Candidate &b) {
                        return std::make_tuple(b.contacts, b.back.y(), a.back.x()) <
                            std::make_tuple(a.contacts, a.back.y(), b.back.x());
                    });
                    for (const Candidate &candidate : ranked) {
                        if (all_held())
                            break;
                        // What it would hold may be held by now.
                        if (intersection(candidate.bead, unheld(get_extents(candidate.bead))).empty())
                            continue;
                        // Leave room to continue past the point of contact to a printable length of one bead width.
                        const double   room = 1.5 * flow.scaled_width();
                        const Polygons near = unheld(get_extents(candidate.axis)
                            .inflated(coord_t(DefaultMiterLimit * room) + SCALED_EPSILON));
                        Polylines parts = intersection_pl(Polylines{candidate.axis}, offset(near, room));
                        parts = diff_pl(parts, occupied_near(candidate.axis));
                        for (Polyline &part : parts)
                            if (part.length() >= flow.scaled_width() - SCALED_EPSILON) {
                                const Polygons    bead = organic_bead(part, flow.scaled_width());
                                const BoundingBox box  = get_extents(bead);
                                if (intersection(bead, unheld(box.inflated(SCALED_EPSILON))).empty())
                                    continue;
                                print_bead(bead);
                                grown.reset();
                                extrusion_entities_append_paths(plane.layer->support_fills.entities, Polylines{std::move(part)},
                                    anchor_role, flow.mm3_per_mm(), flow.width(), flow.height());
                                check_loads(box);
                            }
                    }
                };
                add_axes(std::move(axes));
                if (all_held())
                    break;
                // A line an anchor above only touches leaves no room for a bead on the axis of that anchor. One right
                // beside the line holds it all along, where those tried below run across it or too far from it.
                axes.clear();
                for (size_t i = 0; i < plane.loads.size(); ++ i)
                    if (const Load &load = plane.loads[i]; load.anchor && ! hang[loads.size() + i].empty())
                        append(axes, intersection_pl(
                            to_polylines(offset(occupied_near(load.axis), float(3. * SCALED_EPSILON))),
                            offset(load.axis, float(load.beside() + 0.5 * flow.scaled_width()))));
                if (! axes.empty()) {
                    cut_where_doubling_back(axes, flow.scaled_width());
                    add_axes(std::move(axes));
                }
                if (all_held())
                    break;
                // Pattern lines and earlier anchors can obstruct the projected axis. Find an axis in the remaining
                // legal space, rather than narrowing the bead or overlapping material already printed there.
                axes.clear();
                for (const ExPolygon &free : diff_ex(legal, occupied().polygons))
                    Geometry::MedialAxis(0., get_extents(free).size().cast<double>().norm(), free).build(&axes);
                // A Voronoi junction can split a printable straight run into several short arms. Try continuations
                // through the closest free axis as well; clipping below still enforces the actual bead clearance.
                Polylines  continuations;
                const auto continuation_reaches = reaching_unheld();
                for (const ExPolygon &part : union_ex(unheld())) {
                    const Point center = get_extents(part).center();
                    for (const Polyline &axis : axes) {
                        const Point seed = center.projection_onto(axis);
                        const coord_t reach = coord_t(2.5 * flow.scaled_width());
                        for (const Point &direction : {Point(reach, 0), Point(0, reach), Point(reach, reach), Point(reach, -reach)})
                            if (Polyline axis_on(seed - direction, seed + direction); continuation_reaches(axis_on))
                                continuations.emplace_back(std::move(axis_on));
                    }
                }
                add_axes(std::move(continuations));
                add_axes(std::move(axes));
            }
        // Whether they stand is known once the layers below have theirs, see below. On a belt they may rest on the
        // sloping floor.
        if (plane.roof && ! on_belt && plane.layer->print_z - plane.layer->height > EPSILON)
            plane.roof_anchors = plane.layer->support_fills.entities.size() - first_anchor;
        // Carry only real interface paths that touch this load, rather than an unprinted projection of it. A new
        // anchor on the upper bottom-interface layer must itself acquire footing on the next one down.
        // A roof prints its pattern whatever lies over it, and holds the lines of the roof over it: only the anchors laid
        // on it carry their loads down.
        const BoundingBox           loaded_box = get_extents(loaded);
        std::map<coord_t, Polygons> loaded_reach;
        const auto carry = [&](const ExtrusionPath &path, const Polyline &axis, const bool anchor) {
            if (anchor || path.role() == ExtrusionRole::erSupportMaterialInterface)
                if (auto lower = below(plane.layer->print_z - path.height); lower != planes.end() && lower->first < it->first) {
                    const coord_t  width = scale_(path.width);
                    if (! get_extents(axis).inflated(width).overlap(loaded_box))
                        return;
                    auto [reach, inserted] = loaded_reach.try_emplace(width);
                    if (inserted)
                        reach->second = offset(loaded, 0.5 * double(width));
                    // The last pass leaves out no anchor on a belt, nor one that stands on a bottom interface.
                    const bool judged = anchor && plane.roof && ! on_belt;
                    for (Polyline &part : parts_inside(axis, reach->second)) {
                        const bool on_roof = judged && parts_inside(part, plane.bottom_area).empty();
                        lower->second.carried.push_back({std::move(part), double(width), on_roof});
                    }
                }
        };
        // Of a plane with a roof as well as a bottom interface, the pattern of the bottom interface alone, as far as its
        // beads reach into it.
        std::map<coord_t, Polygons> pattern;
        const ExtrusionEntitiesPtr &entities = plane.layer->support_fills.entities;
        for (size_t k = plane.bottom ? 0 : first_anchor; k < entities.size(); ++ k)
            for_each_extrusion_path(*entities[k], [&](const ExtrusionPath &path) {
                if (k >= first_anchor || ! plane.roof)
                    carry(path, path.as_polyline(), k >= first_anchor);
                else {
                    auto [area, inserted] = pattern.try_emplace(coord_t(scale_(path.width)));
                    if (inserted)
                        area->second = offset(plane.bottom_area, float(0.5 * scale_(path.width)));
                    for (const Polyline &part : intersection_pl(Polylines{ path.as_polyline() }, area->second))
                        carry(path, part, false);
                }
            });
    }
    // An anchor on a roof stands on what the layer below prints there: the support, which may print a gap, or an anchor
    // of its own, or on the model through a bottom interface of its layer. What of it would hang itself is left out,
    // the lowest first, and the load over it hangs as it did: over the hollow inside of a body, a stack of roofs whose
    // lines lie far apart gives a whole chain of anchors nothing to stand on.
    struct Anchored {
        Plane              *plane;
        const SupportLayer *under   = nullptr;
        Polygons            footing = {};
    };
    std::vector<Anchored> anchored;
    for (auto &at : planes)
        if (at.second.roof_anchors > 0) {
            const Plane &plane = at.second;
            const auto   layer = std::find(layers.begin(), layers.end(), plane.layer);
            anchored.push_back({ &at.second });
            if (layer != layers.begin() &&
                std::abs((*std::prev(layer))->print_z - (plane.layer->print_z - plane.layer->height)) < EPSILON)
                anchored.back().under = *std::prev(layer);
        }
    const auto find_footing = [](Anchored &at) {
        throw_if_canceled(*at.plane->layer->object());
        Polygons beads = at.plane->bottom_area;
        if (at.under != nullptr)
            for_each_extrusion_path(at.under->support_fills, [&beads](const ExtrusionPath &path) {
                polygons_append(beads, organic_bead(path.as_polyline(), scale_(path.width)));
            });
        at.footing = offset(union_(beads), float(scaled<double>(0.01)));
    };
    tbb::parallel_for(size_t(0), anchored.size(), [&](const size_t i) { find_footing(anchored[i]); });
    const SupportLayer *changed = nullptr;
    for (Anchored &at : anchored) {
        Plane &plane = *at.plane;
        throw_if_canceled(*plane.layer->object());
        // The anchors of the layer below may have changed since.
        if (changed != nullptr && at.under == changed)
            find_footing(at);
        NearPolygons footing;
        footing.append(std::move(at.footing));
        // It lies on a bead below where the bead takes more than a third of its width, not where they only touch, and
        // bridges a gap as wide as anywhere in the support, or over a roof as wide as the loads over it do above.
        const PrintObject &object    = *plane.layer->object();
        const coord_t      base_span = organic_base_span(object);
        const auto         lower     = below(plane.layer->print_z - plane.layer->height);
        const double       pitch     = lower != planes.end() && lower->second.roof ?
            scale_(support_params.top_interface_spacing) : 0.;
        ExtrusionEntitiesPtr &anchors = plane.layer->support_fills.entities;
        Polylines             kept;
        for (size_t k = anchors.size(), first = k - plane.roof_anchors; k -- > first;)
            for_each_extrusion_path(*anchors[k], [&](const ExtrusionPath &path) {
                const Polyline  axis   = path.as_polyline();
                const double    width  = scale_(path.width);
                const double    beside = anchor_beside * width;
                const Polygons  near   = offset(footing.around({ get_extents(axis).inflated(coord_t(2. * width)) }),
                    float(beside), jtRound, SCALED_EPSILON);
                const Polylines hung   = hanging_parts(axis, width, near,
                    std::max(free_span(object.config(), base_span, width), pitch) + width - 2. * beside);
                if (hung.empty() && ! parts_inside(axis, near).empty())
                    return;
                // Of what is left of it, a piece shorter than two widths would print as a dot.
                kept = diff_pl(Polylines{ axis }, offset(hung, float(scaled<double>(0.01))));
                kept.erase(std::remove_if(kept.begin(), kept.end(), [&](const Polyline &part) {
                    return part.length() < 2. * width || parts_inside(part, near).empty();
                }), kept.end());
                extrusion_entities_append_paths(anchors, std::move(kept), path.role(), path.mm3_per_mm, path.width,
                    path.height);
                plane.layer->support_fills.remove(k);
                changed = plane.layer;
            });
    }
}

Polylines organic_contact_axes(const ExPolygon &region, coord_t width)
{
    const Polygons core = offset(to_polygons(region), -double(width));
    if (core.empty()) return region.medial_axis(0., 2. * width);
    Polylines medial;
    Geometry::MedialAxis(0., get_extents(region).size().cast<double>().norm(), region).build(&medial);
    return diff_pl(intersection_pl(medial, to_polygons(region)), core);
}

static Polylines organic_interface_medial_paths(const ExPolygon &region, coord_t width)
{
    Polylines medial;
    // Use the unpruned oriented Voronoi paths: the ExPolygon wrapper removes
    // endpoint paths shorter than twice the widest section, losing mixed arms.
    Geometry::MedialAxis(0., 2. * width, region).build(&medial);
    return medial;
}

Polylines organic_interface_gap_paths(const ExPolygon &region, const Polygons &material, coord_t width)
{
    const Polygons legal_axes = offset(to_polygons(region), -0.5 * width,
                                      jtRound, SCALED_EPSILON);
    const Polylines thin = intersection_pl(diff_pl(organic_interface_medial_paths(region, width),
        offset(to_polygons(region), -double(width))), legal_axes);
    // Trim against actual material, retaining positive bead overlap at each
    // attachment. Existing pattern axes and their flow remain untouched.
    return diff_pl(thin, material);
}

Polylines organic_missed_outlines(const ExPolygons &islands, const ExtrusionEntityCollection &pattern, const Flow &flow)
{
    std::vector<BoundingBox> boxes;
    boxes.reserve(islands.size());
    for (const ExPolygon &island : islands)
        boxes.emplace_back(get_extents(island));
    std::vector<char> printed(islands.size(), false);
    for_each_extrusion_path(pattern, [&](const ExtrusionPath &path) {
        // A path lies inside the island it was laid on.
        const Point point = path.first_point();
        for (size_t i = 0; i < islands.size(); ++ i)
            if (! printed[i] && boxes[i].contains(point) && islands[i].contains(point))
                printed[i] = true;
    });
    Polylines outlines;
    for (size_t i = 0; i < islands.size(); ++ i)
        if (! printed[i])
            for (const ExPolygon &axes : offset_ex(islands[i], -0.5f * float(flow.scaled_spacing())))
                for (Polyline &outline : draw_perimeters(axes, 0.15 * flow.scaled_spacing()))
                    if (outline.length() >= flow.scaled_width())
                        outlines.emplace_back(std::move(outline));
    return outlines;
}

void NearPolygons::append(Polygons more)
{
    for (Polygon &polygon : more) {
        boxes.emplace_back(get_extents(polygon));
        polygons.emplace_back(std::move(polygon));
    }
}

Polygons NearPolygons::around(const std::vector<BoundingBox> &near) const
{
    Polygons out;
    for (size_t i = 0; i < polygons.size(); ++ i)
        if (std::any_of(near.begin(), near.end(), [&box = boxes[i]](const BoundingBox &other) { return box.overlap(other); }))
            out.push_back(polygons[i]);
    return out;
}

bool NearPolygons::hold(const Point &point) const
{
    int turns = 0;
    for (size_t i = 0; i < polygons.size(); ++ i)
        if (boxes[i].contains(point)) {
            const Points &points = polygons[i].points;
            for (size_t k = 0; k < points.size(); ++ k) {
                const Point &from = points[k], &to = points[k + 1 == points.size() ? 0 : k + 1];
                if ((from.y() <= point.y()) == (to.y() <= point.y()))
                    continue;
                // Of the edges passing right of the point, one going up turns round it to the left, one going down
                // to the right.
                const double side = cross2((to - from).cast<double>(), (point - from).cast<double>());
                if (to.y() > from.y() ? side > 0. : side < 0.)
                    turns += to.y() > from.y() ? 1 : -1;
            }
        }
    return turns > 0;
}

// Whether any of a few points of each of the first outlines of the part lies in the polygons.
static bool any_point_in(const Polygons &part, const NearPolygons &in)
{
    constexpr size_t points_each = 4;
    size_t           left        = 32;
    for (const Polygon &outline : part)
        for (size_t k = 0; k < points_each && k < outline.size() && left > 0; ++ k, -- left)
            if (in.hold(outline.points[k * outline.size() / points_each]))
                return true;
    return false;
}

bool NearPolygons::touch(const Polygons &part) const
{
    // Most parts have a point right over the polygons, which shares area with them grown: found with nothing grown.
    if (grow > 0.f && any_point_in(part, *this))
        return true;
    // A mitered corner reaches up to DefaultMiterLimit times the offset from the outline.
    const BoundingBox box = get_extents(part).inflated(coord_t(DefaultMiterLimit * grow) + SCALED_EPSILON);
    // Not grown, they only clip the part, as their outlines cut at its box do.
    if (grow <= 0.f)
        return ! intersection(part, organic_outlines_into_box(this->around({ box }), box)).empty();
    // Grow only what of them lies near the part, as the whole of them grows there, see organic_footing_near_box():
    // grown whole for each small part of a large layer, they took most of the time of the checks of the layer.
    const Polygons near = organic_footing_near_box(*this, box, grow, jtMiter);
    return ! near.empty() && ! intersection(part, offset(near, grow)).empty();
}

// The area of a bead, see organic_bead(), with arcs of arc_tolerance at its ends and bends.
static Polygons organic_bead(const Polyline &axis, const double width, const double arc_tolerance)
{
    return offset(axis, float(0.5 * width), jtRound, arc_tolerance, etOpenRound);
}

Polygons organic_bead(const Polyline &axis, double width)
{
    return organic_bead(axis, width, SCALED_EPSILON);
}

Polygons organic_bead(const ThickPolyline &middle)
{
    const double step = scaled<double>(0.05);
    Polygons     paths;
    Polyline     run;
    double       least = 0., most = 0.;
    const auto   finish = [&]() {
        if (run.points.size() > 1)
            append(paths, organic_bead(run, most));
        run.points.clear();
    };
    for (size_t i = 0; i + 1 < middle.points.size(); ++ i) {
        const Vec2d  from  = middle.points[i].cast<double>(), to = middle.points[i + 1].cast<double>();
        const double first = middle.width[2 * i], last = middle.width[2 * i + 1];
        const int    parts = 1 + int(std::abs(last - first) / step);
        for (int k = 0; k < parts; ++ k) {
            const double t0 = double(k) / parts, t1 = double(k + 1) / parts;
            const double w0 = first + (last - first) * t0, w1 = first + (last - first) * t1;
            if (run.points.empty() || std::max({ most, w0, w1 }) - std::min({ least, w0, w1 }) > step) {
                finish();
                run.points.emplace_back((from + (to - from) * t0).cast<coord_t>());
                least = std::min(w0, w1);
                most  = std::max(w0, w1);
            } else {
                least = std::min({ least, w0, w1 });
                most  = std::max({ most, w0, w1 });
            }
            run.points.emplace_back((from + (to - from) * t1).cast<coord_t>());
        }
    }
    finish();
    return union_(paths);
}

// What a middle prints without the round ends of its bead, which print nothing, nor the outside of its turns, which
// stays mostly bare: each of its segments apart, cut square.
static Polygons middle_segments(const ThickPolyline &middle)
{
    Polygons segments;
    for (size_t i = 0; i + 1 < middle.points.size(); ++ i) {
        const Vec2d from = middle.points[i].cast<double>(), to = middle.points[i + 1].cast<double>();
        if ((to - from).norm() < SCALED_EPSILON)
            continue;
        const Vec2d side  = perp((to - from).normalized().eval());
        const Vec2d first = 0.5 * middle.width[2 * i] * side, last = 0.5 * middle.width[2 * i + 1] * side;
        segments.emplace_back(Points{ (from - first).cast<coord_t>(), (to - last).cast<coord_t>(),
            (to + last).cast<coord_t>(), (from + first).cast<coord_t>() });
    }
    return union_(segments);
}

// The middle of a round part runs out in branches towards the corners of its outline, most of them shorter than a bead
// is wide. Printed as beads of their own, they would lie over one another. Drop those that lie in what the longer
// middles of the part print, but for a dot that all the dropped ones of it leave bare together. The longest middle of
// the part always stays.
void organic_drop_covered_branches(ThickPolylines &middles, const double bare)
{
    const auto short_one = [](const ThickPolyline &middle) {
        return middle.length() < *std::max_element(middle.width.begin(), middle.width.end());
    };
    if (middles.size() < 2 || std::none_of(middles.begin(), middles.end(), short_one))
        return;
    std::vector<size_t> order(middles.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&middles](const size_t a, const size_t b) {
        return middles[a].length() > middles[b].length(); });
    std::vector<bool> covered(middles.size(), false);
    Polygons          laid, dropped;
    for (const size_t i : order) {
        Polygons own = middle_segments(middles[i]);
        if (! laid.empty() && short_one(middles[i])) {
            Polygons lost = diff_clipped(union_(dropped, own), laid);
            if (area(lost) < bare) {
                covered[i] = true;
                dropped    = std::move(lost);
                continue;
            }
        }
        append(laid, std::move(own));
    }
    size_t i = 0;
    middles.erase(std::remove_if(middles.begin(), middles.end(),
        [&covered, &i](const ThickPolyline &) { return bool(covered[i ++]); }), middles.end());
}

ThickPolylines organic_body_middles(const Polygons &bodies, ExPolygons &axis_regions, const coord_t width,
    const coordf_t strip_widening)
{
    // A wall goes round a part of a body narrower than two lines, as the neck of a small branch merging into it, by
    // running back over its own bead, and does so on every layer the branches take to merge at fine layer heights.
    const float half = 0.5f * float(width);
    ExPolygons looped;
    for (ExPolygon &region : axis_regions) {
        // Clipped to the region: regrown to sharp corners, the sides of a part too narrow to keep are carried on to
        // where they meet, past its end, and the wall round them would print out of the body.
        ExPolygons wide = intersection_ex(opening_ex({ region }, half - float(SCALED_EPSILON)), ExPolygons{ region });
        // A body narrower than two lines all over, a speck or the tip of a branch, keeps its loop.
        if (wide.empty())
            looped.emplace_back(std::move(region));
        else
            append(looped, std::move(wide));
    }
    // The parts of the bodies the walls do not cover, without the slivers along them: the necks, and the strips
    // narrower than a line, as between a hole and the outline, which leave no axis half a line inside it. Taken apart
    // from the necks they run on from, the strips would print in short beads apart from what holds them up. The
    // Voronoi paths are taken unpruned: the ExPolygon wrapper drops the ones shorter than twice the widest section, the
    // whole of a small branch.
    ThickPolylines middles;
    for (const ExPolygon &thin : opening_ex(diff_ex(closing(bodies, float(SCALED_EPSILON)),
                                                    offset_ex(looped, half + ClipperSafetyOffset)), 0.5f * half)) {
        ThickPolylines part;
        Geometry::MedialAxis(half, 2. * double(width), thin).build(&part);
        // Not a dot, which carries far less than its round footprint suggests.
        const double dot = 0.5 * half;
        part.erase(std::remove_if(part.begin(), part.end(),
            [dot](const ThickPolyline &middle) { return middle.length() < dot; }), part.end());
        // A strip narrower than a line prints a bead wider than it is by strip_widening at most: a line wide, it would
        // print out of the body. The widths go by the ends of the segments.
        for (ThickPolyline &middle : part)
            for (coordf_t &wide : middle.width)
                wide = std::max(wide, std::min(coordf_t(width), wide + strip_widening));
        organic_drop_covered_branches(part, 0.15 * double(width) * double(width));
        append(middles, std::move(part));
    }
    axis_regions = std::move(looped);
    return middles;
}

// The outlines near an axis and the thin masks around its stretches: a layer may have thousands of walls, and the whole
// of a large interface clipped against each of them took most of the time of slicing it.
static Polygons outlines_near_axis(const Polygons &outlines, const Polyline &axis)
{
    return organic_outlines_into_box(outlines, get_extents(axis).inflated(2 * SCALED_EPSILON));
}

Polylines organic_uncovered_wall_parts(const Polyline &axis, const Polygons &covered_axes, coord_t width)
{
    const Polygons covered_near = outlines_near_axis(covered_axes, axis);
    // Where the wall runs along the edge of the fill, its axis enters and leaves the covered area
    // every few microns. Each piece would be printed as a dash after a travel of its own.
    // A path covered all along, as the short paths of a bead of a varying width, is left to the fill.
    Polygons     short_covered;
    const double whole = axis.length() - SCALED_EPSILON;
    for (const Polyline &covered : intersection_pl(Polylines{ axis }, covered_near))
        if (covered.length() < width && covered.length() < whole)
            polygons_append(short_covered, offset(covered, float(SCALED_EPSILON), jtRound, SCALED_EPSILON, etOpenRound));
    Polylines parts;
    for (Polyline &part : diff_pl(Polylines{ axis }, short_covered.empty() ? covered_near :
                                                                             diff(covered_near, short_covered)))
        // A piece at an end of the axis continues the wall beyond it.
        if (part.length() >= width || at_axis_end(part, axis))
            parts.emplace_back(std::move(part));
    join_parts_at_seam(parts, axis, width);
    return parts;
}

std::pair<Polylines, Polylines> organic_split_wall_axis(const Polyline &axis, const Polygons &region, coord_t min_length)
{
    // Thin masks around the short stretches between two parts on the other side.
    auto slivers = [&](const Polylines &parts) {
        Polygons result;
        for (const Polyline &part : parts)
            if (part.length() < min_length && !at_axis_end(part, axis))
                polygons_append(result, offset(part, float(SCALED_EPSILON), jtRound, SCALED_EPSILON, etOpenRound));
        return result;
    };
    const Polygons region_near = outlines_near_axis(region, axis);
    const Polygons joined = diff(union_(region_near, slivers(diff_pl(Polylines{ axis }, region_near))),
                                 slivers(intersection_pl(Polylines{ axis }, region_near)));
    std::pair<Polylines, Polylines> parts{ intersection_pl(Polylines{ axis }, joined),
                                           diff_pl(Polylines{ axis }, joined) };
    join_parts_at_seam(parts.first, axis, min_length);
    join_parts_at_seam(parts.second, axis, min_length);
    return parts;
}

Polygons organic_islands_in_walls(const Polygons &islands, const ExtrusionEntityCollection &walls, const Polygons &keep,
    const coord_t width)
{
    Polygons   result;
    ExPolygons narrow = union_safety_offset_ex(islands);
    narrow.erase(std::remove_if(narrow.begin(), narrow.end(), [&keep, width](const ExPolygon &island) {
        return ! opening_ex({ island }, 0.75f * float(width)).empty() ||
            (! keep.empty() && ! intersection(to_polygons(island),
                organic_outlines_into_box(keep, get_extents(island.contour).inflated(SCALED_EPSILON))).empty());
    }), narrow.end());
    if (narrow.empty())
        return result;
    // The axes of the walls with their boxes, as a layer may have thousands of both walls and islands.
    struct Wall
    {
        Polyline    axis;
        BoundingBox box;
        double      width;
    };
    std::vector<Wall> axes;
    for_each_extrusion_path(walls, [&axes](const ExtrusionPath &path) {
        Polyline          axis = path.as_polyline();
        const BoundingBox box  = get_extents(axis);
        axes.push_back({ std::move(axis), box, scale_(path.width) });
    });
    for (const ExPolygon &island : narrow) {
        const BoundingBox near = get_extents(island).inflated(width);
        Polygons          beads;
        bool              runs_on = false;
        for (const Wall &wall : axes) {
            if (! wall.box.overlap(near))
                continue;
            polygons_append(beads, organic_bead(wall.axis, wall.width));
            const double past = total_length(diff_pl(Polylines{ wall.axis }, to_polygons(island)));
            runs_on = runs_on || (past > double(width) && past < wall.axis.length() - SCALED_EPSILON);
        }
        if (runs_on && diff(to_polygons(island), offset(union_(beads), 0.25f * float(width))).empty())
            polygons_append(result, to_polygons(island));
    }
    return result;
}

// The point a length along a polyline, clamped to its ends, and the index of the segment it lies on.
static Point point_at_length(const Points &points, double length, size_t &segment)
{
    for (segment = 0; segment + 1 < points.size(); ++ segment) {
        const Vec2d  step = (points[segment + 1] - points[segment]).cast<double>();
        const double size = step.norm();
        if (length <= size)
            return size > 0. ? points[segment] + (step * (std::max(0., length) / size)).cast<coord_t>() : points[segment];
        length -= size;
    }
    segment = points.size() < 2 ? 0 : points.size() - 2;
    return points.back();
}

Polylines organic_splice_loops_into_walls(Polylines &walls, Polylines loops, const coord_t width)
{
    Polylines apart;
    // Only what comes within a line of the box of a loop can take it. Two units more for the rounding of the projections.
    const coord_t            reach = width + coord_t(SCALED_EPSILON) + 2;
    std::vector<BoundingBox> boxes;
    boxes.reserve(walls.size());
    for (const Polyline &wall : walls)
        boxes.emplace_back(get_extents(wall));
    for (Polyline &loop : loops) {
        // The vertex of the loop and the point of a wall closest to each other, no farther apart than a line.
        double best = double(width) + SCALED_EPSILON;
        size_t best_wall = walls.size(), best_segment = 0, best_vertex = 0;
        Point  best_point;
        BoundingBox around = get_extents(loop);
        around.offset(reach);
        for (size_t i = 0; i < walls.size(); ++ i) {
            if (! boxes[i].overlap(around))
                continue;
            for (size_t s = 0; s + 1 < walls[i].size(); ++ s) {
                const Line segment(walls[i].points[s], walls[i].points[s + 1]);
                if (std::max(segment.a.x(), segment.b.x()) < around.min.x() || std::min(segment.a.x(), segment.b.x()) > around.max.x() ||
                    std::max(segment.a.y(), segment.b.y()) < around.min.y() || std::min(segment.a.y(), segment.b.y()) > around.max.y())
                    continue;
                for (size_t j = 0; j < loop.size(); ++ j) {
                    const Point  projection = loop.points[j].projection_onto(segment);
                    const double distance   = (projection - loop.points[j]).cast<double>().norm();
                    if (distance < best) {
                        best = distance;
                        best_wall = i, best_segment = s, best_vertex = j;
                        best_point = projection;
                    }
                }
            }
        }
        if (best_wall == walls.size()) {
            apart.emplace_back(std::move(loop));
            continue;
        }
        // The wall leaves itself half a line before the point closest to the loop and comes back half a line after it, so
        // that the runs across, a line apart, cover the stretch of the wall between them, and goes round the loop the
        // long way between its points half a line on either side of the vertex closest to the wall: the path does not
        // cross itself or pass over what it has just printed. A loop shorter than two lines is a bead across.
        const Points &wall      = walls[best_wall].points;
        const double  half      = 0.5 * double(width);
        double        to_closest = (best_point - wall[best_segment]).cast<double>().norm();
        for (size_t s = 0; s < best_segment; ++ s)
            to_closest += (wall[s + 1] - wall[s]).cast<double>().norm();
        size_t      leave_segment, back_segment;
        const Point leave = point_at_length(wall, to_closest - half, leave_segment);
        const Point back  = point_at_length(wall, to_closest + half, back_segment);
        // The loop closed, from the vertex closest to the wall round to it.
        Points ring(loop.points.begin() + best_vertex, loop.points.end());
        ring.insert(ring.end(), loop.points.begin(), loop.points.begin() + best_vertex + 1);
        const double ring_length = Polyline(ring).length();
        Points       round;
        if (ring_length > 2. * double(width)) {
            size_t      from_segment, to_segment;
            const Point from = point_at_length(ring, half, from_segment);
            const Point to   = point_at_length(ring, ring_length - half, to_segment);
            round.emplace_back(from);
            round.insert(round.end(), ring.begin() + from_segment + 1, ring.begin() + to_segment + 1);
            round.emplace_back(to);
            // Entered from its end nearer the point the wall leaves at, so that the runs across do not cross.
            auto distance = [](const Point &a, const Point &b) { return (a - b).cast<double>().norm(); };
            if (distance(leave, from) + distance(to, back) > distance(leave, to) + distance(from, back))
                std::reverse(round.begin(), round.end());
        } else
            round.emplace_back(loop.points[best_vertex]);
        Polyline spliced;
        spliced.points.assign(wall.begin(), wall.begin() + leave_segment + 1);
        spliced.points.emplace_back(leave);
        append(spliced.points, std::move(round));
        spliced.points.emplace_back(back);
        spliced.points.insert(spliced.points.end(), wall.begin() + back_segment + 1, wall.end());
        walls[best_wall] = std::move(spliced);
        boxes[best_wall] = get_extents(walls[best_wall]);
    }
    return apart;
}

void organic_mark_double_walls(const SupportGeneratorLayersPtr &base_layers, const SupportParameters &support_params,
    const std::function<void()> &throw_on_cancel)
{
    const coord_t width = support_params.support_material_flow.scaled_width();
    // A region whose outline tree_supports_generate_paths() lays a first wall along, half a line inside the bodies.
    struct Region {
        Polygons polygons;
        // The axis of its second wall, a line inside the first, and the beads of it.
        Polygons second, beads;
        // Large enough for a second wall to start on it, and where one may start.
        bool     large, starts;
    };
    std::vector<std::vector<Region>> regions(base_layers.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, base_layers.size(), 1),
        [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            if (throw_on_cancel)
                throw_on_cancel();
            const SupportGeneratorLayer *layer = base_layers[i];
            const SupportGeneratorLayer *below = i > 0 ? base_layers[i - 1] : nullptr;
            const bool on_below = below != nullptr && std::abs(below->print_z - layer->bottom_z) < EPSILON;
            // The first layer prints all of a body, so a second wall stands on the bed and on the first layer.
            const bool on_solid = layer->bottom_z < EPSILON || (on_below && below->bottom_z < EPSILON);
            for (ExPolygon &region :
                 closing_ex(layer->polygons, float(SCALED_EPSILON), float(SCALED_EPSILON + 0.5 * width))) {
                Polygons second = offset(region, - float(width));
                if (second.empty())
                    continue;
                // A second wall starts on a body large enough where it stands on the bed, on the first layer or on no
                // body, as on the model. One starting higher up would stand over the inside of a body of one wall and
                // print in the air.
                const bool large  = region.area() > support_params.tree_branch_diameter_double_wall_area_scaled;
                Polygons   shape  = to_polygons(std::move(region));
                const bool starts = on_solid || ! on_below ||
                    (large && intersection(shape, ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                        below->polygons, get_extents(shape))).empty());
                Polygons   beads;
                if (large || ! starts)
                    beads = diff(offset(second, 0.5f * float(width)), offset(second, -0.5f * float(width)));
                regions[i].push_back({ std::move(shape), std::move(second), std::move(beads), large, starts });
            }
        }
    }, tbb::simple_partitioner());
    // The beads of the second walls of the layer below. Going up, a second wall goes on wherever its axis lies on them
    // but for less than a line, however small the body gets, so as not to come and go with its area.
    NearPolygons second_below;
    for (size_t i = 0; i < base_layers.size(); ++ i) {
        SupportGeneratorLayer *layer = base_layers[i];
        layer->double_walls.clear();
        // A layer of a wide support has hundreds of regions: each looks only at the beads near its own axis.
        std::vector<char>      goes_on(regions[i].size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, regions[i].size()),
            [&](const tbb::blocked_range<size_t> &range) {
            for (size_t j = range.begin(); j < range.end(); ++ j) {
                const Region     &region = regions[i][j];
                const BoundingBox box    = get_extents(region.second).inflated(SCALED_EPSILON);
                goes_on[j] = region.starts ? region.large : total_length(diff_pl(to_polylines(region.second),
                    organic_outlines_into_box(second_below.around({ box }), box))) < double(width);
            }
        });
        NearPolygons           seconds;
        for (size_t j = 0; j < regions[i].size(); ++ j)
            if (goes_on[j]) {
                append(layer->double_walls, std::move(regions[i][j].polygons));
                seconds.append(std::move(regions[i][j].beads));
            }
        regions[i]   = {};
        second_below = std::move(seconds);
    }
}

static void collect_open_ends(const ExtrusionEntityCollection &collection, Points &ends)
{
    for (const ExtrusionEntity *entity : collection.entities)
        if (entity->is_collection())
            collect_open_ends(*static_cast<const ExtrusionEntityCollection*>(entity), ends);
        else if (!entity->is_loop()) {
            ends.emplace_back(entity->first_point());
            ends.emplace_back(entity->last_point());
        }
}

// Drop the extrusions of a collection that drop() picks, and the collections left empty. Return how many are dropped.
template<typename Drop> static size_t remove_extrusions_if(ExtrusionEntityCollection &collection, const Drop &drop)
{
    size_t                removed  = 0;
    ExtrusionEntitiesPtr &entities = collection.entities;
    // Delete only once the collection holds the extrusions that stay: if drop() throws, it is left whole.
    ExtrusionEntitiesPtr kept, dropped;
    kept.reserve(entities.size());
    dropped.reserve(entities.size());
    for (ExtrusionEntity *entity : entities) {
        bool keep = true;
        if (entity->is_collection()) {
            auto *nested = static_cast<ExtrusionEntityCollection*>(entity);
            removed += remove_extrusions_if(*nested, drop);
            keep = ! nested->empty();
        } else if (drop(*entity)) {
            ++ removed;
            keep = false;
        }
        (keep ? kept : dropped).push_back(entity);
    }
    entities.swap(kept);
    for (ExtrusionEntity *entity : dropped)
        delete entity;
    return removed;
}

// Whether pick() picks any of the extrusions of a collection, asked in the order remove_extrusions_if() asks drop().
template<typename Pick> static bool any_extrusion_of(const ExtrusionEntityCollection &collection, const Pick &pick)
{
    return std::any_of(collection.entities.begin(), collection.entities.end(), [&pick](const ExtrusionEntity *entity) {
        if (entity->is_collection())
            return any_extrusion_of(*static_cast<const ExtrusionEntityCollection*>(entity), pick);
        return bool(pick(*entity));
    });
}

// Removes the paths shorter than a quarter of their bead width, and of the line width, except those joining two other
// paths. Such a path remains where a path is clipped along the edge of a bead and adds next to nothing to the layer, but
// unless the G-code happens to continue another path with it, it is printed as a dot after a travel, often a retraction,
// of its own. A piece of a bead wider than a line, as along a neck, is no dot for being wide.
static void remove_dots(ExtrusionEntityCollection &collection, const Points &sorted_ends, const coord_t width)
{
    remove_extrusions_if(collection, [&sorted_ends, width](const ExtrusionEntity &entity) {
        const auto *path = dynamic_cast<const ExtrusionPath*>(&entity);
        if (path == nullptr || path->length() >= 0.25 * std::min(scale_(path->width), double(width)))
            return false;
        const Point first = path->first_point(), last = path->last_point();
        auto meets_other = [&](const Point &end) {
            const auto [begin, end_range] = std::equal_range(sorted_ends.begin(), sorted_ends.end(), end);
            return end_range - begin > (first == end) + (last == end);
        };
        return !meets_other(first) || !meets_other(last);
    });
}

void organic_remove_dots(ExtrusionEntityCollection &collection, const coord_t width)
{
    Points ends;
    collect_open_ends(collection, ends);
    std::sort(ends.begin(), ends.end());
    remove_dots(collection, ends, width);
}

bool support_role_has_no_flow(const PrintObjectConfig &config, const ExtrusionRole role)
{
    return config.set_other_flow_ratios &&
        ((role == erSupportMaterial && config.support_flow_ratio == 0.) ||
         (role == erSupportMaterialInterface && config.support_interface_flow_ratio == 0.));
}

// How far the arcs around all the beads of a layer, and around where a bead may stand on them, lie inside the circles
// they stand for: Clipper2 rounds the number of their steps, so the last one may be half a step longer and lie about
// twice as far inside. With a tolerance of SCALED_EPSILON a round end takes about fifty points, and uniting and
// clipping them took up to a tenth of the time of slicing.
static double layer_arc_tolerance()
{
    return scaled<double>(.001);
}

Polygons OrganicLayerMaterial::unite(std::vector<Bead> beads)
{
    // United in groups of beads printed one after another, mostly beside each other, in parallel, and then together:
    // the time of a union grows faster than its beads, and a large layer holds thousands.
    constexpr size_t group_size = 32;
    constexpr size_t none       = std::numeric_limits<size_t>::max();
    // Where the beads of the last time are, by their first points.
    using Place = std::tuple<Point, size_t, size_t>;
    std::vector<Place> places;
    for (size_t g = 0; g < m_groups.size(); ++ g)
        for (size_t k = 0; k < m_groups[g].beads.size(); ++ k)
            places.emplace_back(m_groups[g].beads[k].first.first_point(), g, k);
    std::sort(places.begin(), places.end());
    // The group of the last time a bead was in and its place there. A bead taken from there leaves its axis empty.
    const auto place_of = [&](const Bead &bead) {
        const Point &first = bead.first.first_point();
        for (auto it = std::lower_bound(places.begin(), places.end(), Place(first, 0, 0));
             it != places.end() && std::get<0>(*it) == first; ++ it)
            if (const auto [point, g, k] = *it; m_groups[g].beads[k].second == bead.second &&
                m_groups[g].beads[k].first.points == bead.first.points)
                return std::make_pair(g, k);
        return std::make_pair(none, none);
    };
    // A group takes beads of one group of the last time only. It is the same one where it takes all of them in turn.
    struct Taken
    {
        size_t from = none;
        bool   same = true;
    };
    std::vector<Group> groups;
    std::vector<Taken> taken;
    for (Bead &bead : beads) {
        if (bead.first.points.empty())
            continue;
        const auto [from, place] = place_of(bead);
        if (groups.empty() || groups.back().beads.size() == group_size ||
            (from != none && taken.back().from != none && taken.back().from != from)) {
            groups.emplace_back();
            taken.emplace_back();
        }
        taken.back().same = taken.back().same && place == groups.back().beads.size();
        if (from != none)
            taken.back().from = from;
        groups.back().beads.push_back(std::move(from != none ? m_groups[from].beads[place] : bead));
    }
    // The groups to unite, each with the place of its first bead among those to grow.
    std::vector<std::pair<Group*, size_t>> changed;
    std::vector<const Bead*>               grown;
    for (size_t i = 0; i < groups.size(); ++ i)
        if (taken[i].same && groups[i].beads.size() == m_groups[taken[i].from].beads.size())
            groups[i].material = std::move(m_groups[taken[i].from].material);
        else {
            changed.emplace_back(&groups[i], grown.size());
            for (const Bead &bead : groups[i].beads)
                grown.push_back(&bead);
        }
    // Not kept: with their round ends the outlines take far more memory than the axes.
    std::vector<Polygons> outlines(grown.size());
    tbb::parallel_for(size_t(0), grown.size(), [&](const size_t i) {
        outlines[i] = organic_bead(grown[i]->first, grown[i]->second, layer_arc_tolerance());
    });
    tbb::parallel_for(tbb::blocked_range<size_t>(0, changed.size(), 1), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            const auto [group, first] = changed[i];
            Polygons all;
            for (size_t k = 0; k < group->beads.size(); ++ k)
                append(all, std::move(outlines[first + k]));
            group->material = union_(all);
        }
    });
    m_united = changed.size();
    m_groups = std::move(groups);
    if (m_groups.size() == 1) {
        // Nothing to keep: once one of its beads changes, all of them are united anew.
        Polygons material = std::move(m_groups.front().material);
        m_groups.clear();
        return material;
    }
    Polygons covered;
    for (const Group &group : m_groups)
        append(covered, group.material);
    return union_(covered);
}

// Use the same finite-width beads for anchoring and for removing floating support, including their round ends. Here,
// for the cleanup and the warning, ironing, which smooths a contact with next to no material and runs out past it,
// holds nothing up and joins nothing. last holds what is kept of the same layer from the last time, if there is one.
static Polygons support_material(const ExtrusionEntity &fills, const PrintObject *object = nullptr,
    const bool first_layer = false, OrganicLayerMaterial *last = nullptr)
{
    std::vector<OrganicLayerMaterial::Bead> beads;
    for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
        if (path.role() == erIroning)
            return;
        if (object != nullptr) {
            if (path.mm3_per_mm <= 0.)
                return;
            const PrintObjectConfig &config = object->config();
            if (support_role_has_no_flow(config, path.role()) ||
                (config.set_other_flow_ratios && first_layer && object->print()->default_region_config().first_layer_flow_ratio == 0.))
                return;
        }
        beads.emplace_back(path.as_polyline(), scale_(path.width));
    });
    OrganicLayerMaterial once;
    return (last != nullptr ? *last : once).unite(std::move(beads));
}

// Runs task(i) for each support layer i of an object, side by side, the heaviest first by the points of its paths and
// of those of the layer below, which it is checked against.
template<typename Task> static void for_support_layers(const PrintObject &object, const Task &task)
{
    const auto          layers = object.support_layers();
    std::vector<size_t> weights(layers.size(), 0);
    for (size_t i = 0; i < layers.size(); ++ i)
        for_each_extrusion_path(layers[i]->support_fills, [&weights, i](const ExtrusionPath &path) {
            weights[i] += path.polyline.size();
            if (i + 1 < weights.size())
                weights[i + 1] += path.polyline.size();
        });
    parallel_for_heaviest_first(weights, task);
}

void parallel_for_heaviest_first(const std::vector<size_t> &weights, const std::function<void(size_t)> &task)
{
    std::vector<size_t> order(weights.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(),
        [&weights](const size_t a, const size_t b) { return weights[a] > weights[b]; });
    std::atomic<size_t> next { 0 };
    tbb::parallel_for(tbb::blocked_range<size_t>(0, order.size(), 1), [&](const tbb::blocked_range<size_t> &) {
        // A thread waiting for the others within a layer takes no other layer, which would hold this one back.
        tbb::this_task_arena::isolate([&]() { task(order[next.fetch_add(1)]); });
    }, tbb::simple_partitioner());
}

// The area the extrusions of each support layer of an object cover with their width. materials, if set, holds what is
// to be kept of each layer for the next time.
static std::vector<Polygons> support_covered(const PrintObject &object,
    std::vector<OrganicLayerMaterial> *materials = nullptr)
{
    const auto            layers = object.support_layers();
    std::vector<Polygons> covered(layers.size());
    for_support_layers(object, [&object, &layers, &covered, materials](const size_t i) {
        throw_if_canceled(object);
        covered[i] = support_material(layers[i]->support_fills, &object,
            layers[i]->id() == 0 && std::abs(layers[i]->bottom_z()) < EPSILON,
            materials != nullptr ? &(*materials)[i] : nullptr);
    });
    return covered;
}

// Stops a long pass once the slicing is cancelled: one over all the layers at thin layers, or over the lone feet and
// islands of a first layer of thousands of separate supports.
static void throw_if_canceled(const PrintObject &object)
{
    if (object.print()->canceled())
        throw CanceledException();
}

struct ModelFootprint {
    // Built once, then only read, by the layers checked in parallel too, see remove_floating_support_crumbs().
    std::once_flag planar_built;
    Polygons planar;
    std::vector<const ExtrusionPath*> contoured;
    std::vector<std::pair<const ExtrusionPath*, double>> resolved;
    double min_z = 0.;
    double max_z = 0.;
};
struct ModelFootprints {
    std::map<const Layer*, ModelFootprint> layers;
    const std::map<const Layer*, int> *nozzle_layers = nullptr;
    // The copy of the object whose tops the footprints resolved by the tool plan hold, see model_material().
    size_t copy = 0;
    // Without a tool plan, the index of all the layers is built at once, see model_material(), and then the map is
    // only read, by the layers checked in parallel too, see remove_floating_support_crumbs(). With one, the layers
    // are indexed as they are asked for, by one thread.
    std::once_flag indexed;
    // With watched, the support of each layer, whether model_footing() was asked for footing where the slices of the
    // model lie within near_margin of it, and so where other paths of the model could change it.
    const std::vector<Polygons> *watched = nullptr;
    coord_t                      near_margin = 0;
    std::atomic<bool>            near_model { false };
};

// Nozzle variants are assigned after support generation. With an unresolved assignment, keep a top path
// if any possible variant delivers material; a zero on an unrelated nozzle must not hide printed footing.
// The prime tower may print the tops of an object it flushes into with another filament, see model_material().
static bool model_top_has_flow(const PrintRegionConfig &config, const Print &print, const bool flushed)
{
    const auto &ratios = config.top_solid_infill_flow_ratio;
    if (std::none_of(ratios.values.begin(), ratios.values.end(), [](double ratio) { return ratio == 0.; }))
        return true;
    if (std::all_of(ratios.values.begin(), ratios.values.end(), [](double ratio) { return ratio == 0.; }))
        return false;
    if (flushed || print.has_custom_tool_overrides() ||
        (print.is_BBL_printer() && print.get_filament_map_mode() < fmmManual))
        return true;
    const PrintConfig &printer = print.config();
    const bool single_nozzle = print.get_filament_map_mode() != fmmNozzleManual &&
        std::none_of(printer.extruder_max_nozzle_count.values.begin(), printer.extruder_max_nozzle_count.values.end(),
            [](int count) { return count > 1; });
    const auto has_flow = [&](int filament_id) {
        const size_t filament = size_t(filament_id - 1);
        // A single-nozzle grouping uses the installed machine variant, even if a stale filament volume map
        // requests another interchangeable nozzle. Match ToolOrdering's fixed-nozzle path.
        if (single_nozzle) {
            const size_t nozzle = print.get_extruder_id(filament);
            const auto volume = nozzle < printer.nozzle_volume_type.size() ? NozzleVolumeType(printer.nozzle_volume_type.values[nozzle]) : nvtStandard;
            const auto type = ExtruderType(printer.extruder_type.get_at(nozzle));
            const int slot = find_variant_index(get_extruder_variant_string(type, volume), int(nozzle + 1),
                config.print_extruder_variant.values, config.print_extruder_id.values);
            return slot < 0 || ratios.get_at(size_t(slot)) != 0.;
        }
        // apply() resolves a fixed multi-nozzle/volume assignment to its process column.
        const auto &slots = printer.filament_map_2.values;
        return filament >= slots.size() || slots[filament] < 0 || ratios.get_at(size_t(slots[filament])) != 0.;
    };
    // Tool ordering selects a mixed slot's physical components later. Keep possible material from any
    // component rather than mistaking the virtual slot's nominal nozzle for the one that prints it.
    const auto filaments = expand_mixed_filament_ids({config.top_surface_filament_id.value}, printer);
    return filaments.empty() || std::any_of(filaments.begin(), filaments.end(), has_flow);
}

// Export applies these role multipliers after toolpath generation. A zero-flow move deposits no model
// footing, while positive calibration factors retain the nominal bead width used by the slicer.
static bool model_path_has_flow(const ExtrusionPath &path, const PrintRegionConfig &config,
    const PrintObjectConfig &object_config, const bool first_layer, const bool top_has_flow)
{
    if (path.mm3_per_mm <= 0.)
        return false;
    if (path.role() == erTopSolidInfill && !top_has_flow)
        return false;
    if (path.role() == erBottomSurface && config.bottom_solid_infill_flow_ratio == 0.)
        return false;
    if (path.role() == erInternalBridgeInfill && config.internal_bridge_flow == 0.)
        return false;
    if (!object_config.set_other_flow_ratios)
        return true;
    if (first_layer && config.first_layer_flow_ratio == 0.)
        return false;
    switch (path.role()) {
    case erExternalPerimeter: return config.outer_wall_flow_ratio != 0.;
    case erPerimeter: return config.inner_wall_flow_ratio != 0.;
    case erOverhangPerimeter: return config.overhang_flow_ratio != 0.;
    case erInternalInfill: return config.sparse_infill_flow_ratio != 0.;
    case erSolidInfill: return config.internal_solid_infill_flow_ratio != 0.;
    case erGapFill: return config.gap_fill_flow_ratio != 0.;
    default: return true;
    }
}

// Clip in XYZ before projecting: a sloped path can enter and leave the root's Z band several times.
static Polygons contoured_material(const ExtrusionPath &path, const double nominal_z, const double min_z, const double max_z)
{
    Polygons material;
    Polyline run;
    const auto flush = [&] {
        if (run.points.size() > 1)
            append(material, organic_bead(run, scale_(path.width)));
        run.points.clear();
    };
    const double low = scale_(min_z - nominal_z), high = scale_(max_z - nominal_z);
    const auto &points = path.polyline.points;
    for (size_t i = 1; i < points.size(); ++i) {
        const Point3 &a = points[i - 1], &b = points[i];
        double from = 0., to = 1.;
        if (a.z() == b.z()) {
            if (a.z() < low || a.z() > high) {
                flush();
                continue;
            }
        } else {
            const double first = (low - a.z()) / double(b.z() - a.z());
            const double last = (high - a.z()) / double(b.z() - a.z());
            from = std::max(0., std::min(first, last));
            to = std::min(1., std::max(first, last));
            if (from > to) {
                flush();
                continue;
            }
        }
        const auto at = [&](double t) { return Point(a.x() + t * double(b.x() - a.x()), a.y() + t * double(b.y() - a.y())); };
        const Point start = at(from), end = at(to);
        if (!run.points.empty() && run.points.back() != start)
            flush();
        if (run.points.empty())
            run.points.push_back(start);
        run.points.push_back(end);
        if (to < 1.)
            flush();
    }
    flush();
    return material;
}

// The heights at which the top surface of a region delivers material, printed with the filament of the given slot.
static std::vector<double> resolved_top_heights(const PrintObject &object, const Layer &layer, const PrintRegion &region,
    const ToolOrdering &ordering, int layer_index, const unsigned int slot)
{
    const Print &print = *object.print();
    const PrintConfig &printer = print.config();
    const PrintRegionConfig &config = region.config();
    const LayerTools &tools = ordering.tools_for_layer(layer.print_z);
    const auto has_flow = [&](unsigned int filament) {
        size_t column = print.get_extruder_id(filament);
        if (const auto groups = print.get_layered_nozzle_group_result()) {
            const auto nozzle = groups->get_nozzle_for_filament(int(filament), layer_index);
            // Match NOZZLE_CONFIG's published grouping and its missing-entry fallback.
            column = nozzle ? size_t(get_config_index_base(nozzle->volume_type,
                ExtruderType(printer.extruder_type.get_at(nozzle->extruder_id)), nozzle->extruder_id + 1,
                config.print_extruder_variant.values, config.print_extruder_id.values)) : 0;
        }
        return config.top_solid_infill_flow_ratio.get_at(column) != 0.;
    };
    const auto *group = tools.mixed_group_by_slot(slot);
    if (group == nullptr) {
        const unsigned int filament = tools.resolve_mixed(slot);
        if (filament == slot && slot < printer.filament_is_mixed.size() && printer.filament_is_mixed.get_at(slot))
            return {};
        return has_flow(filament) ? std::vector<double>{layer.print_z} : std::vector<double>{};
    }

    // Use the same per-object/per-volume sublayer planes as GCode's emission plan. Their order is already fixed.
    const double height = group->layer_height > 0. ? group->layer_height : layer.height;
    std::vector<double> heights = group->sub_heights;
    const LayerTools::MixedSubLayerGroup::ObjectGradient *gradient = nullptr;
    const bool per_volume = group->is_gradient && std::any_of(group->per_volume_gradient.begin(), group->per_volume_gradient.end(),
        [&object](const auto &entry) { return entry.first.obj == &object; });
    if (per_volume && region.gradient_volume_id().valid()) {
        const auto it = group->per_volume_gradient.find({&object, region.gradient_volume_id()});
        if (it == group->per_volume_gradient.end())
            return {};
        gradient = &it->second;
    } else if (group->is_gradient) {
        const auto it = group->per_object_gradient.find(&object);
        if (it != group->per_object_gradient.end())
            gradient = &it->second;
    }
    if (gradient != nullptr) {
        const double t = gradient->total_layers > 0 ? (2. * gradient->current_idx + 1.) / (2. * gradient->total_layers) : .5;
        const double first = gradient->curve.empty() ?
            gradient->gradient_start + (gradient->gradient_end - gradient->gradient_start) * t : sample_gradient_curve(gradient->curve, t);
        if (per_volume && region.gradient_volume_id().valid() && heights.size() == 2 && gradient->current_idx + 1 == gradient->total_layers) {
            const size_t dominant = first >= .5 ? size_t(group->gradient_first_sorted_idx) : size_t(1 - group->gradient_first_sorted_idx);
            if (group->components_0based[dominant] < group->components_0based[1 - dominant])
                return has_flow(group->components_0based[dominant]) ? std::vector<double>{layer.print_z} : std::vector<double>{};
        }
        for (size_t i = 0; i < heights.size(); ++i)
            heights[i] = (int(i) == group->gradient_first_sorted_idx ? first : 1. - first) * height;
    }
    std::vector<double> result;
    double z = layer.print_z - height;
    for (size_t i = 0; i < heights.size(); ++i) {
        z += heights[i];
        if (has_flow(group->components_0based[i]))
            result.push_back(z);
    }
    return result;
}

// The paths of a model layer that deliver material, see model_path_has_flow().
template<typename Visitor>
static void visit_model_paths(const PrintObject &object, const Layer &layer, const Visitor &visitor)
{
    const bool first = layer.id() == 0 && std::abs(layer.bottom_z()) < EPSILON;
    for (const LayerRegion *region : layer.regions()) {
        const PrintRegionConfig &config = region->region().config();
        const bool top_has_flow = model_top_has_flow(config, *object.print(), object.config().flush_into_objects);
        const auto visit_printed = [&](const ExtrusionPath &path) {
            if (model_path_has_flow(path, config, object.config(), first, top_has_flow))
                visitor(path);
        };
        for_each_extrusion_path(region->perimeters, visit_printed);
        for_each_extrusion_path(region->fills, visit_printed);
    }
}

// Contoured paths may leave their nominal layer's Z band. Index their actual bounds, but construct planar
// footprints only when a root reaches that layer. An unprinted interior of a model outline provides no footing.
static Polygons model_material(const PrintObject &object, const Layer &layer, const double min_z, const double max_z,
    ModelFootprints &cache, const ToolOrdering *ordering)
{
    if (ordering != nullptr) {
        auto [it, inserted] = cache.layers.try_emplace(&layer);
        ModelFootprint &footprint = it->second;
        if (inserted) {
            throw_if_canceled(object);
            footprint.min_z = footprint.max_z = layer.print_z;
            const LayerTools &tools = ordering->tools_for_layer(layer.print_z);
            const WipingExtrusions &wiping = tools.wiping_extrusions();
            const bool flushed = object.config().flush_into_objects && wiping.is_anything_overridden();
            for (const LayerRegion *region : layer.regions()) {
                int layer_index = int(layer.id());
                if (cache.nozzle_layers != nullptr)
                    if (const auto index = cache.nozzle_layers->find(&layer); index != cache.nozzle_layers->end())
                        layer_index = index->second;
                std::map<unsigned int, std::vector<double>> heights_of;
                const auto heights = [&](const unsigned int slot) -> const std::vector<double>& {
                    auto found = heights_of.find(slot);
                    if (found == heights_of.end())
                        found = heights_of.emplace(slot,
                            resolved_top_heights(object, layer, region->region(), *ordering, layer_index, slot)).first;
                    return found->second;
                };
                unsigned int own = (tools.extruder_override == 0 ?
                    region->region().config().top_surface_filament_id.value : int(tools.extruder_override)) - 1;
                // Filaments changed inside the layer print it one after the other, and only the G-code writer knows
                // where each of them starts: a top counts as printed if any of them delivers material on it.
                if (const std::vector<unsigned int> &in_turn = tools.in_layer_extruders; !in_turn.empty()) {
                    const auto printing = std::find_if(in_turn.begin(), in_turn.end(),
                        [&heights](const unsigned int filament) { return !heights(filament).empty(); });
                    own = printing == in_turn.end() ? in_turn.front() : *printing;
                }
                // The plan of a layer can leave out the filaments of an object the prime tower may flush into, which
                // then prints with any filament at hand: one the layer does without prints with its last filament
                // instead, see GCode::process_layer().
                if (const unsigned int resolved = tools.resolve_mixed(own);
                    !tools.extruders.empty() && !tools.has_extruder(resolved) && !tools.is_mixed_slot(resolved))
                    own = tools.extruders.back();
                const std::vector<double> &own_heights = heights(own);
                const auto visit = [&](const ExtrusionPath &path, const std::vector<double> &top_heights) {
                    if (!model_path_has_flow(path, region->region().config(), object.config(),
                            layer.id() == 0 && std::abs(layer.bottom_z()) < EPSILON, true))
                        return;
                    const auto add = [&](double z) {
                        footprint.resolved.emplace_back(&path, z);
                        footprint.min_z = std::min(footprint.min_z, z);
                        footprint.max_z = std::max(footprint.max_z, z);
                        if (path.z_contoured)
                            for (const Point3 &point : path.polyline.points) {
                                footprint.min_z = std::min(footprint.min_z, z + unscale<double>(point.z()));
                                footprint.max_z = std::max(footprint.max_z, z + unscale<double>(point.z()));
                            }
                    };
                    if (path.role() == erTopSolidInfill) {
                        for (double z : top_heights)
                            add(z);
                    } else
                        add(layer.print_z);
                };
                for_each_extrusion_path(region->perimeters,
                    [&](const ExtrusionPath &path) { visit(path, own_heights); });
                // The prime tower prints the parts of a copy of an object it flushes into with the filament it changes
                // to, or with the first or the last filament of the layer, see
                // WipingExtrusions::mark_wiping_extrusions() and ensure_perimeters_infills_order(). Only the tops
                // of the copy the footprints hold ask for it.
                for (const ExtrusionEntity *entity : region->fills.entities) {
                    const std::vector<double> *top_heights = nullptr;
                    for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
                        if (top_heights == nullptr && path.role() == erTopSolidInfill) {
                            const int filament = flushed ? wiping.extruder_override(entity, &object, cache.copy) : -1;
                            top_heights = &heights(filament < 0 ? own : unsigned(filament));
                        }
                        visit(path, top_heights != nullptr ? *top_heights : own_heights);
                    });
                }
            }
        }
        Polygons material;
        if (footprint.max_z >= min_z && footprint.min_z <= max_z)
            for (const auto &[path, z] : footprint.resolved) {
                if (path->z_contoured)
                    append(material, contoured_material(*path, z, min_z, max_z));
                else if (z >= min_z && z <= max_z)
                    append(material, organic_bead(path->as_polyline(), scale_(path->width)));
            }
        return material;
    }
    std::call_once(cache.indexed, [&object, &cache] {
        for (const Layer *model_layer : object.layers()) {
            ModelFootprint &entry = cache.layers[model_layer];
            entry.min_z = entry.max_z = model_layer->print_z;
            visit_model_paths(object, *model_layer, [&](const ExtrusionPath &path) {
                if (path.z_contoured) {
                    entry.contoured.push_back(&path);
                    for (const Point3 &point : path.polyline.points) {
                        const double z = model_layer->print_z + unscale<double>(point.z());
                        entry.min_z = std::min(entry.min_z, z);
                        entry.max_z = std::max(entry.max_z, z);
                    }
                }
            });
        }
    });
    const auto found = cache.layers.find(&layer);
    if (found == cache.layers.end())
        return {};
    ModelFootprint &footprint = found->second;
    if (footprint.max_z < min_z || footprint.min_z > max_z)
        return {};
    Polygons material;
    if (layer.print_z >= min_z && layer.print_z <= max_z) {
        // Built once, the first time it is asked for, while other layers build theirs.
        std::call_once(footprint.planar_built, [&] {
            Polygons planar;
            visit_model_paths(object, layer, [&](const ExtrusionPath &path) {
                if (!path.z_contoured)
                    append(planar, organic_bead(path.as_polyline(), scale_(path.width)));
            });
            footprint.planar = union_(planar);
        });
        material = footprint.planar;
    }
    for (const ExtrusionPath *path : footprint.contoured)
        append(material, contoured_material(*path, layer.print_z, min_z, max_z));
    return material;
}

// Material on the support layers immediately below layer i.
static Polygons support_below(const PrintObject &object, const std::vector<Polygons> &covered, const size_t i)
{
    const auto     layers = object.support_layers();
    const coordf_t bottom = layers[i]->print_z - layers[i]->height;
    Polygons       below;
    for (size_t j = i; j -- > 0 && layers[j]->print_z > bottom - EPSILON;)
        if (layers[j]->print_z < bottom + EPSILON)
            append(below, covered[j]);
    return below;
}

// How far material reaches beyond its outline for a bead to stand on it: beads touching by their round ends stand on
// each other.
static float footing_reach() { return float(scaled<double>(0.01)); }

// The material support_below() of layer i grown by footing_reach. Model footing, when permitted, is added by
// floating_islands() and LayerFooting.
static Polygons support_footing(const PrintObject &object, const std::vector<Polygons> &covered, const size_t i)
{
    return offset(support_below(object, covered, i), footing_reach());
}

// Where the axis of a bead width wide stands on footing: within half its width of it. trim_unsupported_base() joins the
// ends it cuts along the edge of that reach grown by SCALED_EPSILON, which holds them, and the reach takes such a join in
// with a margin of as much again: lying on its edge, rounding would leave the join over nothing. Round a corner a join
// comes out of the reach between the points of its arcs, see layer_arc_tolerance(), a few hundredths of a millimetre at
// a time, which it bridges.
static float bead_reach_offset(const double width)
{
    return float(.5 * width + 2. * SCALED_EPSILON);
}
static Polygons bead_reach(const Polygons &footing, const double width)
{
    return offset(footing, bead_reach_offset(width), jtRound, layer_arc_tolerance());
}

// Where the axes of a layer leave what holds up the narrowest of them, a wider bead reaching only farther. Clipping all the
// axes of a layer at once takes about as long as clipping one against the whole layer and most layers leave nothing outside,
// so the test of a run, which needs the reach of its own width, is left to the axes near such a piece.
class AxesOutsideReach {
public:
    void add(Polyline axis, const coord_t width)
    {
        if (axis.points.size() < 2)
            return;
        m_narrowest = std::min(m_narrowest, width);
        m_axes.emplace_back(std::move(axis));
    }
    // reach(width) is where the axis of a bead width wide stands, see bead_reach().
    template<typename Reach> void clip(const Reach &reach)
    {
        if (! m_axes.empty())
            for (const Polyline &piece : diff_pl(m_axes, reach(m_narrowest)))
                m_boxes.emplace_back(get_extents(piece).inflated(SCALED_EPSILON));
    }
    bool near(const Polyline &axis) const
    {
        const BoundingBox box = get_extents(axis);
        return std::any_of(m_boxes.begin(), m_boxes.end(), [&box](const BoundingBox &other) { return box.overlap(other); });
    }
    // Whether the axis of a path width wide may leave its reach. The box of a wall round a body holds all that lies
    // outside in it, so its segments tell: one away from all of that lies in the reach of the narrowest, and so in that
    // of its own width, but where that is wider by no more than the points offset() drops from an outline, see
    // ClipperOffsetShortestEdgeFactor, its arcs, see layer_arc_tolerance(), and rounding move it: there the whole box
    // tells.
    bool left_by(const Polyline &axis, const coord_t width) const
    {
        const BoundingBox        box = get_extents(axis);
        std::vector<BoundingBox> close;
        std::copy_if(m_boxes.begin(), m_boxes.end(), std::back_inserter(close),
            [&box](const BoundingBox &other) { return box.overlap(other); });
        if (close.empty())
            return false;
        if (width != m_narrowest && double(width - m_narrowest) <=
                ClipperOffsetShortestEdgeFactor * double(width + m_narrowest) + 6. * layer_arc_tolerance())
            return true;
        for (size_t i = 0; i + 1 < axis.size(); ++ i) {
            BoundingBox segment;
            segment.merge(axis.points[i]);
            segment.merge(axis.points[i + 1]);
            if (std::any_of(close.begin(), close.end(),
                    [&segment](const BoundingBox &other) { return segment.overlap(other); }))
                return true;
        }
        return false;
    }
    // Marks the paths of a bead that do not leave their reach as held, and tells whether any does.
    bool mark_held(std::vector<BeadPiece> &pieces) const
    {
        for (BeadPiece &piece : pieces)
            piece.held = ! this->left_by(piece.axis, piece.width);
        return std::any_of(pieces.begin(), pieces.end(), [](const BeadPiece &piece) { return ! piece.held; });
    }

private:
    Polylines                m_axes;
    std::vector<BoundingBox> m_boxes;
    coord_t                  m_narrowest = std::numeric_limits<coord_t>::max();
};

// How far below a support layer the model it stands on may lie: the bottom Z distance as the trees round it to whole
// layers, see TreeSupportSettings::z_distance_bottom_layers, farther than the distance itself with an independent support
// layer height, but at least 0.1 mm, which a bead laid over a surface is taken to sag across: five layers of 0.02 mm,
// about the diameter of a round bead with the cross-section of a support line of a 0.4 mm nozzle at those layers. At
// layers over 0.1 mm it admits no layer more.
static double model_footing_gap(const PrintObject &object)
{
    const double gap    = object.slicing_parameters().gap_object_support;
    const double layer  = object.config().layer_height.value;
    const int    layers = TreeSupport3D::z_distance_in_layers(scaled<coord_t>(gap), scaled<coord_t>(layer));
    return std::max({ gap, layers * layer, 0.1 });
}

// The bounding box of slice k of a layer of the model.
static BoundingBox slice_box(const Layer &layer, const size_t k)
{
    return k < layer.lslices_bboxes.size() ? layer.lslices_bboxes[k] : get_extents(layer.lslices[k].contour);
}

// Whether the slices of the model layers printed from min_z to max_z lie within margin of support.
static bool model_slices_near(const PrintObject &object, const Polygons &support, const double min_z, const double max_z,
    const coord_t margin)
{
    if (support.empty())
        return false;
    const BoundingBox box = get_extents(support).inflated(margin);
    Polygons          grown;
    for (const Layer *model_layer : object.layers()) {
        if (model_layer->print_z > max_z)
            break;
        if (model_layer->print_z < min_z)
            continue;
        for (size_t k = 0; k < model_layer->lslices.size(); ++ k) {
            if (! slice_box(*model_layer, k).overlap(box))
                continue;
            if (grown.empty())
                grown = offset(support, float(margin));
            if (! intersection(grown, to_polygons(model_layer->lslices[k])).empty())
                return true;
        }
    }
    return false;
}

// The model material within model_footing_gap() below support layer i, which the support may stand on unless it is on the
// build plate only.
static Polygons model_footing(const PrintObject &object, const size_t i, ModelFootprints &model, const ToolOrdering *ordering)
{
    const SupportLayer &layer  = *object.support_layers()[i];
    const double        bottom = layer.print_z - layer.height;
    const double        gap    = model_footing_gap(object);
    if (model.watched != nullptr && ! model.near_model.load(std::memory_order_relaxed) &&
        model_slices_near(object, (*model.watched)[i], bottom - gap - EPSILON, bottom + EPSILON, model.near_margin))
        model.near_model.store(true, std::memory_order_relaxed);
    Polygons            material;
    for (const Layer *model_layer : object.layers())
        append(material, model_material(object, *model_layer, bottom - gap - EPSILON, bottom + EPSILON, model, ordering));
    return union_(material);
}

// A bead with the axis its paths make together, see for_each_bead_pieces(), and the gap it bridges, see free_span().
struct PiecedBead {
    std::vector<BeadPiece> pieces;
    Polyline               axis;
    coord_t                gap;

    bool uniform() const
    {
        return std::all_of(pieces.begin(), pieces.end(),
            [this](const BeadPiece &piece) { return piece.width == pieces.front().width; });
    }
    // Orders beads by what they print and bridge, which the runs of them that hang depend on.
    bool operator<(const PiecedBead &other) const
    {
        return gap != other.gap ? gap < other.gap :
            std::lexicographical_compare(pieces.begin(), pieces.end(), other.pieces.begin(), other.pieces.end(),
                [](const BeadPiece &a, const BeadPiece &b) {
                    return a.width != b.width ? a.width < b.width : a.axis.points < b.axis.points;
                });
    }
};

// The footing of support layer i, see support_footing(), alone or with the model footing within reach below added, and
// where a bead of each width stands on it, see bead_reach(). What lies below a layer does not change while the layer is
// cleaned, so its checks share them, each found once and only once asked for: grown again for each check, the footing
// of the whole layer took most of their time. The reach near a few beads is grown for each of them instead, see
// grow_shared_reaches().
class LayerFooting {
public:
    LayerFooting(const PrintObject &object, const std::vector<Polygons> &covered, const size_t i,
        ModelFootprints &model, const ToolOrdering *ordering) :
        m_object(object), m_covered(covered), m_i(i), m_model_prints(model), m_ordering(ordering)
    {}
    const Polygons &polygons(const bool with_model) { return footing(with_model).polygons; }
    // The polygons of the footing with their boxes.
    const NearPolygons &near_polygons(const bool with_model)
    {
        Footing &f = footing(with_model);
        if (f.near.polygons.empty())
            f.near.append(f.polygons);
        return f.near;
    }
    const Polygons &reach(const bool with_model, const coord_t width)
    {
        Footing &f = footing(with_model);
        auto [it, inserted] = f.reach.try_emplace(width);
        if (inserted)
            it->second = bead_reach(f.polygons, double(width));
        return it->second;
    }
    // The reach of a width if reach() or find_reaches() found it already.
    const Polygons *found_reach(const bool with_model, const coord_t width)
    {
        const Footing &f  = footing(with_model);
        const auto     it = f.reach.find(width);
        return it == f.reach.end() ? nullptr : &it->second;
    }
    // Finds the reaches of several widths at once, in parallel, for reach() and found_reach().
    void find_reaches(const bool with_model, const std::vector<coord_t> &widths)
    {
        Footing                                     &f = footing(with_model);
        std::vector<std::pair<coord_t, Polygons *>> missing;
        for (const coord_t width : widths)
            if (auto [it, inserted] = f.reach.try_emplace(width); inserted)
                missing.emplace_back(width, &it->second);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, missing.size()), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t i = range.begin(); i < range.end(); ++ i)
                *missing[i].second = bead_reach(f.polygons, double(missing[i].first));
        });
    }
    // The polygons of the footing that may share area with what lies within box: those whose boxes overlap it, with the
    // contour of each hole among them.
    Polygons near(const bool with_model, const BoundingBox &box) { return near_polygons(with_model).around({ box }); }
    // Whether the island of the layer that point lies in, of any size, only grazes the footing it may stand on: each of
    // its contacts is less than a twentieth of a square line, and those of several beads side by side do not add up to
    // one that holds them. To be asked only once the layer itself changes no more.
    bool grazes(const Point &point)
    {
        if (! m_islands)
            m_islands = union_ex(m_covered[m_i]);
        const auto island = std::find_if(m_islands->begin(), m_islands->end(),
            [&point](const ExPolygon &other) { return other.contains(point); });
        if (island == m_islands->end())
            return false;
        const auto [it, inserted] = m_grazes.try_emplace(&*island, false);
        if (inserted) {
            const double     least    = 0.1 * organic_sliver_area(m_object);
            const ExPolygons contacts = intersection_ex(to_polygons(*island),
                near(! m_object.config().support_on_build_plate_only, get_extents(*island)));
            it->second = std::none_of(contacts.begin(), contacts.end(),
                [least](const ExPolygon &contact) { return contact.area() >= least; });
        }
        return it->second;
    }
    // The runs that hang of the beads judged so far, see beads_hanging_runs(): the tongues of a layer and its warning
    // look at mostly the same beads.
    using HangingRuns = std::map<PiecedBead, std::vector<BeadRun>>;
    HangingRuns &hanging(const bool with_model) { return footing(with_model).hanging; }

private:
    struct Footing {
        Polygons                    polygons;
        std::map<coord_t, Polygons> reach;
        NearPolygons                near;
        HangingRuns                 hanging;
    };
    Footing &footing(const bool with_model)
    {
        if (! m_support) {
            m_support.emplace();
            m_support->polygons = support_footing(m_object, m_covered, m_i);
        }
        if (! with_model)
            return *m_support;
        if (! m_with_model) {
            m_with_model.emplace();
            m_with_model->polygons = m_support->polygons;
            append(m_with_model->polygons,
                offset(model_footing(m_object, m_i, m_model_prints, m_ordering), footing_reach()));
        }
        return *m_with_model;
    }

    const PrintObject           &m_object;
    const std::vector<Polygons> &m_covered;
    const size_t                 m_i;
    ModelFootprints             &m_model_prints;
    const ToolOrdering          *m_ordering;
    std::optional<Footing>       m_support;
    std::optional<Footing>       m_with_model;
    // The islands of the layer itself, and which of them grazes() found to graze.
    std::optional<ExPolygons>         m_islands;
    std::map<const ExPolygon *, bool> m_grazes;
};

// The islands of a layer that meet what is below them, grown by footing_reach(), over next to nothing: islands of a few
// beads at most, up to 4 square line widths, over less than a twentieth of one. They touch it with an edge only, which
// holds nothing, while what it leaves of their beads is too short for hanging_runs() to tell of. So the warning tells
// of each of them, but cleanup does not drop them as islands on nothing.
struct GrazingIslands
{
    // See organic_sliver_area(): half a square line width. An island below it is no bead.
    const double sliver;
    ExPolygons   islands;
};

// The islands standing on neither support below nor permitted model material within model_footing_gap(). The first
// layer stands on the bed. With grazing, its islands become those of the layer that only graze both.
static ExPolygons floating_islands(const PrintObject &object, const std::vector<Polygons> &covered, const size_t i,
    ModelFootprints &model, const ToolOrdering *ordering = nullptr, GrazingIslands *grazing = nullptr)
{
    if (grazing != nullptr)
        grazing->islands.clear();
    const SupportLayer &layer = *object.support_layers()[i];
    if (layer.print_z - layer.height < EPSILON)
        return {};
    // Grown by footing_reach only near each island it is checked against.
    NearPolygons footing;
    footing.grow = footing_reach();
    footing.append(support_below(object, covered, i));
    bool model_checked = object.config().support_on_build_plate_only;
    const auto add_model_footing = [&] {
        if (model_checked)
            return;
        footing.append(model_footing(object, i, model, ordering));
        model_checked = true;
    };
    // The islands are checked each on its own, in parallel: a layer of many bodies holds many of them.
    enum class Stand : char { Nowhere, Grazes, Stands };
    ExPolygons         islands = union_ex(covered[i]);
    std::vector<Stand> stand(islands.size());
    const auto         stands  = [&footing, grazing](const ExPolygon &island) {
        const Polygons part = to_polygons(island);
        if (! footing.touch(part))
            return Stand::Nowhere;
        if (grazing == nullptr || island.area() < grazing->sliver || island.area() > 8. * grazing->sliver)
            return Stand::Stands;
        // Most lie well over the footing as it is: grow only what of it lies near the others, as touch() does.
        const double      least = 0.1 * grazing->sliver;
        const coord_t     reach = coord_t(DefaultMiterLimit * footing.grow) + SCALED_EPSILON;
        const BoundingBox box   = get_extents(part).inflated(reach);
        if (area(intersection(part, organic_outlines_into_box(footing.around({ box }), box))) >= least)
            return Stand::Stands;
        const Polygons near = offset(organic_footing_near_box(footing, box, footing.grow, jtMiter), footing.grow);
        return area(intersection(part, near)) >= least ? Stand::Stands : Stand::Grazes;
    };
    const auto         check   = [&](const size_t from) {
        using Range = tbb::blocked_range<size_t>;
        tbb::parallel_for(Range(from, islands.size()), [&](const Range &range) {
            for (size_t k = range.begin(); k < range.end(); ++ k)
                stand[k] = stands(islands[k]);
        });
    };
    check(0);
    ExPolygons floating;
    for (size_t k = 0; k < islands.size(); ++ k) {
        // Most islands stand on support. Avoid constructing model footprints until one actually needs them: the islands
        // from this one on are checked again with them.
        if (stand[k] != Stand::Stands && ! model_checked) {
            add_model_footing();
            check(k);
        }
        if (stand[k] != Stand::Stands)
            (stand[k] == Stand::Nowhere ? floating : grazing->islands).emplace_back(std::move(islands[k]));
    }
    return floating;
}

static bool organic(const PrintObjectConfig &config)
{
    return is_tree_organic(config.support_type, config.support_style);
}

// Whether an object prints Organic support with a hollow base.
static bool hollow_organic(const PrintObjectConfig &config)
{
    return organic(config) &&
        (config.support_base_pattern == smpDefault || config.support_base_pattern == smpNone);
}

// The gap of a hollow base. A hollow base lays no lines of the base pattern, so their spacing means nothing to it and is
// not read; the gap is set by the support line and the layer height instead. The gap S is how wide a gap a line of the
// lowest roof layer spans between the bodies and the inner trees under it, see generate_support_areas(): every point
// of a roof is to lie within half of S plus half a line of what holds it, the inner trees stand sqrt(3) * (tip radius +
// that reach) apart, and free_span() lets any bead of the base, walls and trees, bridge as far, and those of roofs too,
// but where their lines are set to lie farther apart, see roof_span(). One value for the whole object keeps the trees,
// the trimming of the base and the check of what hangs agreeing on what holds. The warning leaves out some of what
// hangs, see untold_share().
//
// The trade-off: a narrower gap holds a roof at more points, a wider one grows fewer and larger trees. Below about three
// lines the gain at the roof does not show on prints while the cost does: bodies full of tiny trees, loops hardly wider
// than a line, with more travels, retractions and stringing, a support harder to remove and slower to generate. So the
// gap grows with the line, as everything of the trees does, and with the layer:
//
//     S = clamp(7 * layer height, line, 3 * line)
//
// - Three lines at most. With layers about half a line high, 0.1 mm under 0.22 mm lines and 0.2 mm under 0.42 mm lines,
//   prints left the underside of a roof over a gap of three lines as clean as over a gap of one, and the support came
//   off more easily. Wider gaps printed no better, while they leave the lines of a roof hanging over longer stretches.
// - One line at least, at fine layers. A line 0.02 mm high bridges next to nothing: under 0.22 mm lines the lowest roof
//   layer tore over the gaps between the trees with a gap of one line and more with three. No gap makes such layers
//   bridge, only thicker support layers would, but the narrowest gap the trees keep, one line, as a tree narrower than
//   that prints no loop (see prints_loop in organic_grow_trees_inside_hollow_bodies()), tears least.
// - In between, the gap follows the layer height, a thicker line bridging farther. Seven layer heights reach three lines
//   at layers 0.43 lines high, about where the three-line prints were made, and leave one line at layers a seventh of a
//   line high and finer, 0.03 mm under 0.22 mm lines. The factor is fitted to these two points, not derived: prints at
//   the heights in between, 0.06 mm under 0.22 mm lines, are yet to calibrate it.
//
// The layer height of the object is taken, the gap being one for the whole object: Organic supports print their layers
// above the first layer of the object that high, see layer_z(). They refuse a variable layer height (see
// Print::validate()), but a style of normal supports left with a tree support type, which SupportParameters resolves to
// Organic, escapes that check: its support still prints layers of that height beside the thinner or thicker layers of
// the object, and bridges as far. Nor does the precise Z height, which stretches or squeezes the top layers of the
// object to meet its height, change the layers of the support.
coord_t organic_base_span(const PrintObject &object)
{
    const SupportMaterialPattern base = object.config().support_base_pattern.value;
    if (base != smpDefault && base != smpNone)
        return scaled<coord_t>(object.config().support_base_pattern_spacing.value);
    const coord_t line = support_material_flow(&object).scaled_width();
    return std::clamp(coord_t(std::llround(scaled<double>(7. * object.config().layer_height.value))), line, 3 * line);
}

// The longest bridge between two bearings the support allows: a line across the gap of the base, see
// organic_base_span(), the gap a roof spans between the bodies it lies on, see generate_support_areas(), or for a line
// of a roof its own gap instead, see roof_span(), or between two lines of a bottom interface, which the bodies standing
// on it span. It is the length of the run of a bead out of reach of its bearings, see
// bead_reach(), so the gap in the material the bead crosses may be a width wider.
static double free_span(const PrintObjectConfig &config, const coord_t base_span, const double width)
{
    const int bottom_layers = config.support_interface_bottom_layers.value < 0 ? config.support_interface_top_layers.value :
        config.support_interface_bottom_layers.value;
    return std::max(double(base_span), bottom_layers > 0 ? scale_(config.support_bottom_interface_spacing.value) : 0.) + width;
}

// The gap the lines of a roof bridge, as organic_base_span() is that of the base: as far as they lie apart, which the
// model over them bridges too.
static coord_t roof_span(const PrintObjectConfig &config, const coord_t base_span)
{
    return config.support_ironing.value || config.support_interface_top_layers.value <= 0 ? base_span :
        std::max(base_span, scaled<coord_t>(config.support_interface_spacing.value));
}

// Whether a support path is printed flat and with some flow, as what holds up the support above.
static bool flat_support(const PrintObjectConfig &config, const ExtrusionPath &path)
{
    return is_support(path.role()) && ! path.z_contoured && path.mm3_per_mm > 0. && ! support_role_has_no_flow(config, path.role());
}

// Calls visitor with each bead of a collection, which a multi-path or a loop prints in several paths.
template<typename Visitor> static void for_each_bead(const ExtrusionEntityCollection &collection, Visitor &&visitor)
{
    for (const ExtrusionEntity *entity : collection.entities)
        if (entity->is_collection())
            for_each_bead(*static_cast<const ExtrusionEntityCollection*>(entity), visitor);
        else
            visitor(*entity);
}

// Calls visitor with the paths of each bead of a collection that is_piece takes, as pieces in the order they are
// printed, and the axis they make together: the ends of the paths of a bead, split where its width changes, are no ends
// of the bead. A path is_piece does not take parts the bead.
template<typename IsPiece, typename Visitor>
static void for_each_bead_pieces(const ExtrusionEntityCollection &collection, const IsPiece &is_piece,
    Visitor &&visitor)
{
    std::vector<BeadPiece> pieces;
    const auto flush = [&] {
        Polyline axis;
        for (const BeadPiece &piece : pieces) {
            const bool joins = ! axis.points.empty() && axis.last_point() == piece.axis.first_point();
            axis.points.insert(axis.points.end(), piece.axis.points.begin() + (joins ? 1 : 0), piece.axis.points.end());
        }
        if (axis.points.size() >= 2)
            visitor(pieces, axis);
        pieces.clear();
    };
    for_each_bead(collection, [&](const ExtrusionEntity &bead) {
        for_each_extrusion_path(bead, [&](const ExtrusionPath &path) {
            if (is_piece(path))
                pieces.push_back(BeadPiece{ path.as_polyline(), coord_t(scale_(path.width)) });
            else
                flush();
        });
        flush();
    });
}

// Whether an outline reaches into box: an edge of it meets the box, or it lies around the box.
static bool reaches_into(const Polygon &outline, const BoundingBox &box)
{
    for (size_t i = 0; i < outline.size(); ++ i)
        if (Line edge(outline.points[i], outline.points[(i + 1) % outline.size()]); edge.clip_with_bbox(box))
            return true;
    return outline.contains(box.center());
}

// An outline that does not reach into the box lies all out of it. Cut, one that only passes by a corner of the box
// keeps all its points, and clipping against many of them takes a time quadratic in them.
Polygons organic_outlines_into_box(const Polygons &outlines, const BoundingBox &box)
{
    Polygons out;
    for (const Polygon &outline : outlines)
        if (Polygon cut = ClipperUtils::clip_clipper_polygon_with_subject_bbox(outline, box); reaches_into(cut, box))
            out.push_back(std::move(cut));
    return out;
}

// Of a small part of the body around a few points of its contour first: a wide body is wide near most of them, and has
// many points. A mitered corner pointing into the body reaches DefaultMiterLimit times inset, so what is left of the
// part farther than that from its cut is left of the body too, but for a strip as thin as the points offset() drops may
// leave.
bool organic_inset_leaves_some(const Polygons &body, const float inset)
{
    constexpr size_t many_points = 200, places = 4;
    const Points    &contour     = body.front().points;
    if (contour.size() > many_points)
        for (size_t k = 0; k < places; ++ k) {
            const Point      &at     = contour[k * contour.size() / places];
            const BoundingBox around = BoundingBox(at, at).inflated(DefaultMiterLimit * inset);
            const BoundingBox cut    = around.inflated((DefaultMiterLimit + 1.) * inset);
            const Polygons    part   = intersection(organic_outlines_into_box(body, cut), Polygons{ cut.polygon() });
            if (area(intersection(offset(part, - inset), Polygons{ around.polygon() })) > 0.1 * inset * inset)
                return true;
        }
    return ! offset(body, - inset).empty();
}

// The sides of box a point lies beyond, a bit each, as ClipperUtils::clip_clipper_polygon_with_subject_bbox() takes
// them.
static int sides_beyond(const BoundingBox &box, const Point &point)
{
    return int(point.x() < box.min.x()) | int(point.x() > box.max.x()) << 1 | int(point.y() < box.min.y()) << 2 |
        int(point.y() > box.max.y()) << 3;
}

// Whether the segments ab and cd come within distance of each other: an end of one lies that close to the other, or
// they cross.
static bool segments_within(const Point &a, const Point &b, const Point &c, const Point &d, const double distance)
{
    const double limit = distance * distance;
    if (Line::distance_to_squared(a, c, d) <= limit || Line::distance_to_squared(b, c, d) <= limit ||
        Line::distance_to_squared(c, a, b) <= limit || Line::distance_to_squared(d, a, b) <= limit)
        return true;
    const auto turn = [](const Point &p, const Point &q, const Point &r) {
        return cross2(Vec2d((q - p).cast<double>()), Vec2d((r - p).cast<double>()));
    };
    return turn(a, b, c) * turn(a, b, d) < 0. && turn(c, d, a) * turn(c, d, b) < 0.;
}

// offset() grows each piece of an outline, an edge or the join at a point, within reach of it: delta for a round join,
// the miter limit times delta for a mitered one. It unites what it grows and rounds the points where grown pieces
// cross, and what grows into the box farther from its sides than the reach grows from the edges meeting the box,
// between such points or the ends of the edges grown: a bead along the edge of the reach could hang or not by the
// slope of an edge rounded otherwise. A piece grown crosses such an edge grown only if it lies within twice the reach
// of it, which an outline whose box does not overlap the box may too.
//
// The cut drops points out of the box beside neighbours out of it on the same side, see
// ClipperUtils::clip_clipper_polygon_with_subject_bbox(): each point of the box lies inside as many of the cut outlines
// as of the whole ones, and each edge meeting the box stays as it is. It keeps the points of each edge within twice
// the reach of an edge meeting the box too, with the neighbours that set the joins offset() places at them, and the
// points farthest each way, which keep the box of each outline. So of what it changes only the chord replacing a run
// of points dropped may come that near such an edge, and then it keeps the run too; an outline that does not reach
// into the box and has no edge that near is left out. Where offset() would not grow the whole or the cut outlines as
// one group, see offset_as_group(), uniting what it grows of each outline alone first, which rounds where a far piece
// of it crosses a piece near the box, where the cut turns the sign of the area of an outline, by which offset() takes
// it for a contour or a hole, and where offset() would drop a point of a cut outline, the outlines near the box are
// taken whole. offset() drops a point closer than a fraction of the offset to the last one it kept, going around an
// outline from its first point, and which of two such points it keeps sets the slope of an edge: the outlines are cut
// as offset() takes them, and two points the cut leaves as close would turn an edge again.
Polygons organic_footing_near_box(const NearPolygons &footing, const BoundingBox &box, const float delta,
    const JoinType join)
{
    Polygons     whole   = footing.around({ box });
    Polygons     thinned = offset_input(whole, delta);
    const double reach   = (join == jtRound ? 1. : DefaultMiterLimit) * std::abs(double(delta));
    const double apart   = 2. * reach + double(SCALED_EPSILON);
    // The edges meeting the box but those farther inside it than apart, which nothing out of the box comes near.
    const BoundingBox        inner = box.inflated(- (apart + 1.));
    std::vector<Line>                                 edges;
    std::vector<AABBTreeIndirect::BoundingBoxWrapper> spans;
    BoundingBox                                       zone;
    // The sides of the box each point lies beyond, outline after outline.
    std::vector<int>    beyond;
    std::vector<size_t> firsts;
    beyond.reserve(count_points(thinned));
    firsts.reserve(thinned.size());
    const auto          add_sides = [&box, &beyond, &firsts](const Polygon &outline) {
        firsts.push_back(beyond.size());
        for (const Point &point : outline.points)
            beyond.push_back(sides_beyond(box, point));
    };
    for (const Polygon &outline : thinned) {
        add_sides(outline);
        const int *sides = beyond.data() + firsts.back();
        for (size_t i = 0, n = outline.size(); i < n; ++ i) {
            const size_t next = i + 1 < n ? i + 1 : 0;
            const Point &a = outline.points[i], &b = outline.points[next];
            if ((sides[i] & sides[next]) != 0 || (inner.contains(a) && inner.contains(b)))
                continue;
            if (Line edge(a, b); edge.clip_with_bbox(box)) {
                BoundingBox span;
                span.merge(a);
                span.merge(b);
                span.offset(std::ceil(apart));
                zone.merge(span);
                // BoundingBoxWrapper grows each box by SCALED_EPSILON: taken off first, so that it takes in no outline
                // farther away.
                spans.emplace_back(edges.size(), span.inflated(- SCALED_EPSILON));
                edges.emplace_back(a, b);
            }
        }
    }
    // The boxes of the edges grown by apart, so that each segment is looked for only among those its box overlaps:
    // many strips across a long box would make the search quadratic in them. Most segments lie out of all of them,
    // and out of the box around them all, which rejects them at once.
    using Tree = AABBTreeIndirect::Tree<2, coord_t>;
    Tree reaches;
    reaches.build_modify_input(spans);
    const auto overlaps = [&reaches, &zone](const Point &low, const Point &high, const auto &visit) {
        if (zone.defined && high.x() >= zone.min.x() && low.x() <= zone.max.x() && high.y() >= zone.min.y() &&
            low.y() <= zone.max.y())
            AABBTreeIndirect::traverse(reaches, AABBTreeIndirect::intersecting(Tree::BoundingBox(low, high)),
                [&visit](const Tree::Node &node) { return ! visit(node.idx); });
    };
    // The outlines out of the box that come that near such an edge.
    for (size_t i = 0; ! reaches.empty() && i < footing.polygons.size(); ++ i)
        if (const BoundingBox &other = footing.boxes[i]; ! other.overlap(box)) {
            bool near = false;
            overlaps(other.min, other.max, [&near](size_t) {
                near = true;
                return true;
            });
            if (! near)
                continue;
            whole.push_back(footing.polygons[i]);
            for (Polygon &outline : offset_input(Polygons{ footing.polygons[i] }, delta)) {
                add_sides(outline);
                thinned.push_back(std::move(outline));
            }
        }
    // Whether the segment ab comes within apart of an edge meeting the box: the first near one ends the search.
    const auto near_edges = [&](const Point &a, const Point &b) {
        bool near = false;
        overlaps(a.cwiseMin(b), a.cwiseMax(b), [&](const size_t i) {
            near = segments_within(a, b, edges[i].a, edges[i].b, apart);
            return near;
        });
        return near;
    };
    // A point in the box, and both points of an edge within apart of an edge meeting it, are kept with the neighbours
    // that set the joins offset() places at them: the corner of a miter, and for any join the crossing of both edges
    // grown, where offset() cuts a concave corner if the edges are long enough, see OffsetConcaveCrossing() in
    // Clipper2.
    Polygons            near;
    // The outlines as offset_as_group() takes them.
    std::vector<double> whole_areas, near_areas;
    BoundingBoxes       whole_boxes, near_boxes;
    std::vector<char>   keep;
    std::vector<size_t> kept;
    near.reserve(thinned.size());
    for (size_t k = 0; k < thinned.size(); ++ k) {
        const Polygon &outline = thinned[k];
        const Points  &points  = outline.points;
        const size_t   n       = points.size();
        const int     *sides   = beyond.data() + firsts[k];
        const auto    hold   = [&keep, n](const size_t at) {
            keep[(at + n - 1) % n] = keep[at] = keep[(at + 1) % n] = 1;
        };
        keep.assign(n, 0);
        bool        close     = false;
        size_t      extreme[] = { 0, 0, 0, 0 };
        BoundingBox extent(points.front(), points.front());
        for (size_t i = 0; i < n; ++ i) {
            const Point &point = points[i];
            const size_t next  = i + 1 < n ? i + 1 : 0;
            if (point.x() < extent.min.x()) {
                extent.min.x() = point.x();
                extreme[0]     = i;
            } else if (point.x() > extent.max.x()) {
                extent.max.x() = point.x();
                extreme[1]     = i;
            }
            if (point.y() < extent.min.y()) {
                extent.min.y() = point.y();
                extreme[2]     = i;
            } else if (point.y() > extent.max.y()) {
                extent.max.y() = point.y();
                extreme[3]     = i;
            }
            // A point in the box is kept with its neighbours, and an edge from it reaches into the box.
            if (sides[i] == 0)
                hold(i);
            else if (sides[next] != 0 && near_edges(point, points[next])) {
                close = true;
                hold(i);
                hold(next);
            }
        }
        for (const size_t i : extreme)
            keep[i] = 1;
        // The cut as ClipperUtils::clip_clipper_polygon_with_subject_bbox() makes it, keeping those points as well, and
        // the runs of points whose chords come within apart of an edge meeting the box.
        for (bool cut_again = true; cut_again;) {
            kept.clear();
            int last = sides[n - 1];
            for (size_t i = 0; i < n && ! (i + 1 == n && kept.empty()); ++ i)
                if (keep[i] || (last & sides[i] & sides[i + 1 < n ? i + 1 : kept.front()]) == 0) {
                    kept.push_back(i);
                    last = sides[i];
                }
            cut_again = false;
            for (size_t j = 0; j < kept.size(); ++ j)
                if (const size_t from = kept[j], to = kept[(j + 1) % kept.size()];
                    (from + 1) % n != to && near_edges(points[to], points[from])) {
                    for (size_t i = (from + 1) % n; i != to; i = (i + 1) % n)
                        keep[i] = 1;
                    cut_again = true;
                }
        }
        Polygon cut;
        cut.points.reserve(kept.size());
        for (const size_t i : kept)
            cut.points.push_back(points[i]);
        const double area = outline.area();
        whole_areas.push_back(area);
        whole_boxes.push_back(extent);
        // An outline that does not reach into the box lies all out of it.
        if (! close && ! reaches_into(cut, box))
            continue;
        const double cut_area = cut.area();
        if (cut_area == 0. || (cut_area > 0.) != (area > 0.))
            return whole;
        near_areas.push_back(cut_area);
        near_boxes.push_back(get_extents(cut));
        near.push_back(std::move(cut));
    }
    return ! offset_as_group(whole_areas, whole_boxes) || ! offset_as_group(near_areas, near_boxes) ||
        count_points(offset_input(near, delta)) < count_points(near) ? whole : near;
}

// Where a bead width wide stands as far as around from path, see bead_reach(), grown from footing within a box around
// the path only: Arachne prints the paths of a bead of several widths each as wide as it fits, and growing the footing
// of the whole layer for each width took most of the time of the checks. The box leaves out only footing farther from
// the path than around, more than the reach extends from the path and the caps of the ends of a seam from it.
static Polygons bead_reach_near(const NearPolygons &footing, const coord_t width, const Polyline &path,
    const coord_t around)
{
    BoundingBox box = get_extents(path);
    box.offset(double(around) + scaled<double>(.1));
    return bead_reach(organic_footing_near_box(footing, box, bead_reach_offset(double(width)), jtRound),
        double(width));
}

// Grows the reach of a width for the whole layer, see LayerFooting::find_reaches(), only where the boxes of those of
// beads that wide are as large together as the box around all of the footing, with the room between the bodies, or
// where there are many of them, each of which reads all the points of the outlines near it: Arachne may lay beads of
// a hundred widths on a layer, most of them one bead each. For the others it is to be grown near each bead, see
// bead_reach_near(): up to 15 of them on one small body grow the same outlines, each for itself.
static void grow_shared_reaches(LayerFooting &footing, const bool with_model,
    const std::vector<const PiecedBead*> &beads)
{
    if (beads.empty())
        return;
    constexpr double          many  = 16.;
    const Vec2d               size  = get_extents(footing.near_polygons(with_model).polygons).size().cast<double>();
    const double              whole = size.x() * size.y();
    std::map<coord_t, double> spans;
    for (const PiecedBead *bead : beads) {
        const coord_t width = bead->pieces.front().width;
        const Vec2d   box   = get_extents(bead->axis).inflated(2. * double(width)).size().cast<double>();
        spans[width] += box.x() * box.y() + whole / many;
    }
    std::vector<coord_t> widths;
    for (const auto &[width, span] : spans)
        if (span > whole)
            widths.push_back(width);
    footing.find_reaches(with_model, widths);
}

// The runs that hang of each of the beads of a layer from first on, see bead_hanging_runs(). Those not known yet are
// checked each on its own, in parallel: one of a width against the reach of it, found first or grown near the bead, and
// one of several widths against the footing near it, read only.
static std::vector<std::vector<BeadRun>> beads_hanging_runs(const PrintObject &object,
    const std::vector<PiecedBead> &beads, const size_t first, LayerFooting &footing, const bool with_model)
{
    LayerFooting::HangingRuns                          &known = footing.hanging(with_model);
    std::vector<const std::vector<BeadRun> *>           found(beads.size(), nullptr);
    std::vector<LayerFooting::HangingRuns::value_type*> missing;
    for (size_t i = first; i < beads.size(); ++ i) {
        const auto [it, inserted] = known.try_emplace(beads[i]);
        found[i] = &it->second;
        if (inserted)
            missing.push_back(&*it);
    }
    const NearPolygons *footing_near = missing.empty() ? nullptr : &footing.near_polygons(with_model);
    std::vector<const PiecedBead*> uniform;
    for (const auto *entry : missing)
        if (entry->first.uniform())
            uniform.push_back(&entry->first);
    grow_shared_reaches(footing, with_model, uniform);
    std::vector<const Polygons *> reaches(missing.size(), nullptr);
    for (size_t i = 0; i < missing.size(); ++ i)
        if (missing[i]->first.uniform())
            reaches[i] = footing.found_reach(with_model, missing[i]->first.pieces.front().width);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, missing.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            // The beads of one layer may take more than a second.
            throw_if_canceled(object);
            const PiecedBead &bead = missing[i]->first;
            const Polygons   *reach = reaches[i];
            Polygons          own;
            if (bead.uniform() && reach == nullptr) {
                const coord_t width = bead.pieces.front().width;
                own   = bead_reach_near(*footing_near, width, bead.axis, width);
                reach = &own;
            }
            missing[i]->second = bead_hanging_runs(bead.pieces, bead.axis,
                [reach](coord_t) -> const Polygons & { return *reach; },
                [footing_near](const coord_t width, const Polyline &path, const coord_t around) {
                    return bead_reach_near(*footing_near, width, path, around);
                },
                [&](const double width) { return free_span(object.config(), bead.gap, width); });
        }
    });
    std::vector<std::vector<BeadRun>> hanging(beads.size());
    for (size_t i = first; i < beads.size(); ++ i)
        hanging[i] = *found[i];
    return hanging;
}

// How much of what hangs the warning leaves out because it prints well enough, from none, 0, to the most, 1. The higher
// a line is against its width, the farther it prints over nothing, see organic_base_span(). At layers up to a fifth of
// a support line high the warning tells of all that hangs. At layers from 0.27 of one on, 0.12 mm under lines of 0.42
// mm among them, it leaves out the most, and in between evenly more. These steps are chosen, not measured on prints.
static double untold_share(const PrintObject &object)
{
    const double height_in_lines = object.config().layer_height.value / support_material_flow(&object).width();
    return std::clamp((height_in_lines - 0.20) / (0.27 - 0.20), 0., 1.);
}

// Whether the warning tells of a run of a bead that hangs, share being untold_share(). At the most it leaves out runs
// up to five widths of their own paths long that end in the air or are bent, and straight bridges up to ten.
static bool run_told(const PrintObjectConfig &config, const PiecedBead &bead, const BeadRun &run, const double share)
{
    if (share == 0.)
        return true;
    // Closed on itself where the round caps of its ends touch, see varying_bead_hanging_runs().
    const bool closed = bead.axis.first_point().distance_to(bead.axis.last_point()) <=
        0.5 * double(bead.pieces.front().width + bead.pieces.back().width);
    return bead_run_hangs(run, bead.axis, closed, 1. + share * (5. - 1.), [&](const double width) {
        const double span = free_span(config, bead.gap, width);
        return span + share * (10. * width - span);
    });
}

// The number of runs of the beads of layer i, fills, outside its floating islands that hang, see hanging_parts(), over
// the material below: the support below and, where the support may stand on it, the model. Sideways contact joins such
// a run to a rooted XY island but puts nothing below it, so the island check does not see it. Without those run_told()
// leaves out for share, but where their island only grazes that material, which holds none of it.
static size_t hanging_runs(const PrintObject &object, const size_t i, const ExtrusionEntityCollection &fills,
    const ExPolygons &floating, LayerFooting &footing, const coord_t base_span, const double share)
{
    const SupportLayer &layer  = *object.support_layers()[i];
    const auto         &config = object.config();
    // The raft prints lines of its own, spaced as it is set to.
    if (layer.print_z - layer.height < EPSILON || i < object.slicing_parameters().raft_layers() || !hollow_organic(config))
        return 0;
    const auto flat = [&config](const ExtrusionPath &path) { return flat_support(config, path); };
    AxesOutsideReach outside;
    for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
        if (flat(path))
            outside.add(path.as_polyline(), coord_t(scale_(path.width)));
    });
    outside.clip([&footing](const coord_t width) -> const Polygons & { return footing.reach(false, width); });
    // A path not printed flat holds nothing up and parts the bead.
    std::vector<PiecedBead> beads;
    for (const bool roof : { false, true }) {
        const coord_t gap = roof ? roof_span(config, base_span) : base_span;
        for_each_bead_pieces(fills,
            [&](const ExtrusionPath &path) {
                return flat(path) && (path.role() == erSupportMaterialInterface) == roof;
            },
            [&](const std::vector<BeadPiece> &pieces, const Polyline &axis) {
                if (PiecedBead bead{ pieces, axis, gap };
                    outside.mark_held(bead.pieces) && std::none_of(floating.begin(), floating.end(),
                        [&](const ExPolygon &island) { return island.contains(axis.first_point()); }))
                    beads.push_back(std::move(bead));
            });
    }
    std::vector<std::vector<BeadRun>> hanging = beads_hanging_runs(object, beads, 0, footing, false);
    // Most beads stand on support. Construct the model footing only once one needs it: the beads from the first that
    // does on are checked again with it.
    const auto first = std::find_if(hanging.begin(), hanging.end(),
        [](const std::vector<BeadRun> &runs) { return ! runs.empty(); });
    if (first != hanging.end() && ! config.support_on_build_plate_only) {
        // An interface on the model may be a bottom one, which its paths do not tell from a roof: no model lies over it
        // for the lines of a roof to bridge as.
        if (number_of_support_interface_bottom_layers(config) > 0) {
            std::vector<size_t>            indices;
            std::vector<const PiecedBead*> judged;
            for (size_t k = first - hanging.begin(); k < beads.size(); ++ k)
                if (beads[k].gap > base_span && ! hanging[k].empty()) {
                    indices.push_back(k);
                    judged.push_back(&beads[k]);
                }
            for (const bool with_model : { false, true })
                grow_shared_reaches(footing, with_model, judged);
            for (const size_t k : indices) {
                const auto reach = [&footing, &bead = beads[k]](const bool with_model) {
                    const coord_t   width = bead.pieces.front().width;
                    const Polygons *found = footing.found_reach(with_model, width);
                    return found == nullptr ?
                        bead_reach_near(footing.near_polygons(with_model), width, bead.axis, width) :
                        organic_outlines_into_box(*found, get_extents(bead.axis).inflated(width));
                };
                if (! intersection_pl(diff_pl(Polylines{ beads[k].axis }, reach(false)), reach(true)).empty())
                    beads[k].gap = base_span;
            }
        }
        hanging = beads_hanging_runs(object, beads, first - hanging.begin(), footing, true);
    }
    size_t told = 0;
    for (size_t k = 0; k < beads.size(); ++ k)
        told += std::count_if(hanging[k].begin(), hanging[k].end(), [&](const BeadRun &run) {
            return run_told(config, beads[k], run, share) || footing.grazes(beads[k].axis.first_point());
        });
    return told;
}

// Appends the print Z of layer i for each of its floating islands at least min_area large, each of its grazing ones,
// see GrazingIslands, and each run of its beads, fills, outside them that hangs over footing, see hanging_runs().
// base_span is organic_base_span() of the object and share its untold_share(), or 0 for all that hangs, the same on all
// of its layers.
static void append_floating_heights(std::vector<coordf_t> &heights, const PrintObject &object, const size_t i,
    const ExtrusionEntityCollection &fills, ExPolygons floating, const ExPolygons &grazing, LayerFooting &footing,
    const coord_t base_span, const double share, const double min_area = 0.)
{
    const size_t large = std::count_if(floating.begin(), floating.end(),
        [min_area](const ExPolygon &island) { return island.area() >= min_area; });
    append(floating, grazing);
    heights.insert(heights.end(), large + grazing.size() +
        hanging_runs(object, i, fills, floating, footing, base_span, share), object.support_layers()[i]->print_z);
}

// On a belt printer the floor slopes, and support ends on it at any height: the checks below, which know a flat bed only,
// would take a part resting on the belt for one standing on nothing.
static bool on_belt(const PrintObject &object)
{
    BeltFloorContext belt;
    return belt.init(object.slicing_parameters(), object.print()->config());
}

double organic_sliver_area(const PrintObject &object)
{
    const double width = SupportParameters(object).support_material_flow.scaled_width();
    return 0.5 * width * width;
}

std::vector<coordf_t> floating_support_islands(const PrintObject &object, const double min_area, const bool for_warning)
{
    if (on_belt(object))
        return {};
    const std::vector<Polygons> covered = support_covered(object);
    std::vector<coordf_t>       floating;
    ModelFootprints            model;
    const coord_t               base_span = organic_base_span(object);
    const double                share     = for_warning ? untold_share(object) : 0.;
    GrazingIslands              grazing{ organic_sliver_area(object) };
    for (size_t i = 0; i < covered.size(); ++ i) {
        throw_if_canceled(object);
        LayerFooting footing(object, covered, i, model, nullptr);
        ExPolygons   islands = floating_islands(object, covered, i, model, nullptr, &grazing);
        append_floating_heights(floating, object, i, object.support_layers()[i]->support_fills, std::move(islands),
            grazing.islands, footing, base_span, share, min_area);
    }
    return floating;
}

std::vector<coordf_t> floating_support_islands(const PrintObject &object, const double min_area, const ToolOrdering &ordering,
    const std::map<const Layer*, int> &nozzle_layers)
{
    if (on_belt(object) || ordering.empty())
        return {};
    const std::vector<Polygons> covered = support_covered(object);
    std::vector<coordf_t> floating;
    const coord_t base_span = organic_base_span(object);
    const double share = untold_share(object);
    GrazingIslands grazing{ organic_sliver_area(object) };
    // The prime tower may print the tops of the copies of an object it flushes into with other filaments than each
    // other: the support they share stands on nothing where it does so over any of them. Copies whose tops print
    // with the same filaments stand alike, so one of them is checked for all.
    std::vector<std::vector<int>> top_filaments(object.instances().size());
    if (object.config().flush_into_objects && top_filaments.size() > 1)
        for (const Layer *layer : object.layers()) {
            const WipingExtrusions &wiping = ordering.tools_for_layer(layer->print_z).wiping_extrusions();
            if (wiping.is_anything_overridden())
                for (const LayerRegion *region : layer->regions())
                    for (const ExtrusionEntity *entity : region->fills.entities) {
                        bool top = false;
                        for_each_extrusion_path(*entity, [&top](const ExtrusionPath &path) {
                            top |= path.role() == erTopSolidInfill;
                        });
                        if (top)
                            for (size_t copy = 0; copy < top_filaments.size(); ++copy)
                                top_filaments[copy].push_back(wiping.extruder_override(entity, &object, copy));
                    }
        }
    std::vector<size_t> copies;
    for (size_t copy = 0; copy < std::max<size_t>(top_filaments.size(), 1); ++copy)
        if (std::none_of(copies.begin(), copies.end(),
                [&top_filaments, copy](size_t checked) { return top_filaments[checked] == top_filaments[copy]; }))
            copies.push_back(copy);
    for (const size_t copy : copies) {
        ModelFootprints model;
        model.nozzle_layers = &nozzle_layers;
        model.copy = copy;
        std::vector<coordf_t> of_copy;
        for (size_t i = 0; i < covered.size(); ++i) {
            throw_if_canceled(object);
            LayerFooting footing(object, covered, i, model, &ordering);
            ExPolygons   islands = floating_islands(object, covered, i, model, &ordering, &grazing);
            append_floating_heights(of_copy, object, i, object.support_layers()[i]->support_fills, std::move(islands),
                grazing.islands, footing, base_span, share, min_area);
        }
        organic_add_copy_heights(floating, of_copy);
    }
    return floating;
}

bool organic_top_flow_depends_on_nozzle(const PrintObject &object)
{
    const auto regions = object.all_regions();
    return std::any_of(regions.begin(), regions.end(), [](const PrintRegion &region) {
        const auto &ratios = region.config().top_solid_infill_flow_ratio.values;
        return std::any_of(ratios.begin(), ratios.end(), [](double ratio) { return ratio == 0.; }) &&
            std::any_of(ratios.begin(), ratios.end(), [](double ratio) { return ratio != 0.; });
    });
}

// Whether the settings of the object, flushed into or not, call for checking the warning of its Organic support again
// once the tool plan is known.
static bool final_check_called_for(const PrintObject &object, const bool flushed)
{
    const auto &config = object.config();
    const Print &print = *object.print();
    // An automatic nozzle assignment, or the tool plan of an object the prime tower may flush into, picks the nozzle
    // that prints a top only after the support is generated.
    const bool nozzle_picked_late = flushed ||
        (print.is_BBL_printer() && is_auto_filament_map_mode(print.get_filament_map_mode()));
    return !config.support_on_build_plate_only && organic(config) && !on_belt(object) &&
        (print.has_custom_tool_overrides() || has_any_mixed_filament(print.config().filament_is_mixed.values) ||
            (nozzle_picked_late && organic_top_flow_depends_on_nozzle(object)));
}

bool organic_support_needs_final_check(const PrintObject &object)
{
    return !object.support_layers().empty() && final_check_called_for(object, object.config().flush_into_objects);
}

bool organic_support_final_check_ends_with_flushing(const PrintObject &object)
{
    // Reads no support layers: a copy of an identical object takes them over after its support step is done, see
    // PrintObject::copy_layers_from_shared_object().
    return final_check_called_for(object, true) && !final_check_called_for(object, false);
}

bool organic_flushing_changes_top_footing(const PrintObject &object)
{
    const auto regions = object.all_regions();
    return std::any_of(regions.begin(), regions.end(), [&object](const PrintRegion &region) {
        return model_top_has_flow(region.config(), *object.print(), true) !=
            model_top_has_flow(region.config(), *object.print(), false);
    });
}

std::string organic_support_warning_message(const PrintObject &object)
{
    // Going up, a height for each place.
    const std::vector<coordf_t> &places = object.organic_support_heights().heights;
    if (places.empty())
        return {};
    std::vector<coordf_t> heights;
    std::unique_copy(places.begin(), places.end(), std::back_inserter(heights),
        [](double a, double b) { return std::abs(a - b) < EPSILON; });
    constexpr size_t max_heights = 5;
    std::string list;
    for (size_t i = 0; i < std::min(heights.size(), max_heights); ++i)
        list += (i == 0 ? "" : ", ") + float_to_string_decimal_point(heights[i], 2);
    std::string message = Slic3r::format(
        // TRN %1% is the object name. A sentence listing the heights of these parts follows.
        _u8L("It seems the organic supports of object %1% have parts printed with nothing under them."),
        object.model_object()->name);
    if (hollow_organic(object.config()))
        // TRN Follows the sentence about the parts of organic supports printed with nothing under them.
        message += " " + _u8L("A filled base pattern, such as Rectilinear, may support some of them.");
    return message + " " + (heights.size() > max_heights ?
        // TRN Follows the sentences about the parts of organic supports printed with nothing under them. %1% lists the
        // lowest heights in millimetres; %2% is the number of all such places, at these heights and higher up. It ends
        // the message, with no full stop after it.
        Slic3r::format(_u8L("The lowest of them start at Z (mm): %1%, ... (total places: %2%)"), list, places.size()) :
        // TRN Follows the sentences about the parts of organic supports printed with nothing under them. %1% lists all
        // of their heights in millimetres. It ends the message, with no full stop after it.
        Slic3r::format(_u8L("They start at Z (mm): %1%"), list));
}

void organic_add_copy_heights(std::vector<coordf_t> &heights, const std::vector<coordf_t> &copy_heights)
{
    std::vector<coordf_t> all;
    all.reserve(std::max(heights.size(), copy_heights.size()));
    std::set_union(heights.begin(), heights.end(), copy_heights.begin(), copy_heights.end(), std::back_inserter(all));
    heights = std::move(all);
}

void organic_update_support_warning(PrintObject &object, std::vector<coordf_t> heights)
{
    std::sort(heights.begin(), heights.end());
    const PrintObject *shared = object.get_shared_object();
    // Taken before the state mutex, which reading it takes too.
    const PrintStateBase::TimeStamp shared_timestamp =
        shared == nullptr ? 0 : shared->step_state_with_timestamp(posSupportMaterial).timestamp;
    // With the state mutex held: Print::apply() reads the heights and writes the name to word the warning anew for an
    // object renamed.
    object.compose_step_warning(posSupportMaterial, PrintStateBase::WarningLevel::NON_CRITICAL,
        [&object, &heights, shared, shared_timestamp] {
            object.set_organic_support_heights({ std::move(heights), shared, shared_timestamp });
            return organic_support_warning_message(object);
        },
        PrintStateBase::SlicingOrganicSupportWarning);
}

void organic_update_loaded_support_warning(PrintObject &object)
{
    if (object.support_layers().empty() || ! organic(object.config()))
        return;
    const SupportParameters support_params(object);
    organic_update_support_warning(object,
        floating_support_islands(object, scaled<double>(1.) * support_params.support_material_flow.scaled_width(),
            true));
}

void organic_update_shared_support_warning(PrintObject &object)
{
    const PrintObject *shared = object.get_shared_object();
    if (shared == nullptr)
        return;
    auto warns = [](const PrintObject &of) {
        const auto state = of.step_state_with_warnings(posSupportMaterial);
        return state.state == PrintStateBase::DONE && std::any_of(state.warnings.begin(), state.warnings.end(),
            [](const PrintStateBase::Warning &warning) {
                return warning.current && warning.message_id == PrintStateBase::SlicingOrganicSupportWarning;
            });
    };
    // This object takes over the layers again on every slice, which clears its warning. The check by the tool ordering
    // may not run again, and may find for this object what it does not for the other one: the tops of the two may print
    // with different filaments. So it keeps the heights found for it while the support it shares stays as generated
    // then, and takes those of the other object else.
    const PrintObject::OrganicSupportHeights &own = object.organic_support_heights();
    if (own.shared == shared && own.shared_support_timestamp == shared->step_state_with_timestamp(posSupportMaterial).timestamp)
        organic_update_support_warning(object, own.heights);
    else if (warns(*shared))
        organic_update_support_warning(object, shared->organic_support_heights().heights);
}

// What the first layer of the support of an object covers on the bed.
struct SupportOnBed
{
    // None where the support has no layer on the bed, or prints nothing there.
    const ExtrusionEntityCollection         *fills   = nullptr;
    bool                                     organic = false;
    Polygons                                 base;
    Polygons                                 interfaces;
    BoundingBox                              box;
    // Of a flange whose lines lie no farther apart than what stands on them is wide: they hold it wherever they run.
    std::shared_ptr<const SupportParameters> solid;
};

static SupportOnBed support_on_bed(const PrintObject &object, const ExtrusionEntityCollection &fills)
{
    SupportOnBed             out;
    const PrintObjectConfig &config = object.config();
    float                    width  = 0.f;
    for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
        if (path.mm3_per_mm <= 0. || path.role() == erIroning || support_role_has_no_flow(config, path.role()))
            return;
        path.polygons_covered_by_spacing(path.role() == erSupportMaterialInterface ? out.interfaces : out.base, 0.f);
        width = std::max(width, path.width);
    });
    if (out.base.empty() && out.interfaces.empty())
        return out;
    // Between the lines of a sparse flange the place is taken as well, but not beside its outline.
    const double   density = std::max(.01, .01 * config.raft_first_layer_density.value);
    ExPolygons     parts   = union_ex(out.base);
    Polygons       outlines;
    for (ExPolygon &part : parts)
        outlines.emplace_back(std::move(part.contour));
    out.base = intersection(closing(out.base, float(.5 * scale_(width) * (1. / density - 1.) + SCALED_EPSILON)),
        union_(outlines));
    // So is it between the lines of interfaces, where an outline has no room, see refill_solid_flanges().
    out.interfaces = closing(out.interfaces, float(.75 * scale_(width)));
    out.box        = get_extents(out.base);
    out.box.merge(get_extents(out.interfaces));
    out.organic    = organic(config);
    out.fills      = &fills;
    if (out.organic && ! out.base.empty())
        if (const auto params = std::make_shared<const SupportParameters>(object);
            first_layer_gap(params->first_layer_flow, density) <= narrowest_bead(object, *params))
            out.solid = params;
    return out;
}

const SupportLayer* support_layer_on_bed(const PrintObject &object)
{
    if (object.support_layers().empty() || on_belt(object))
        return nullptr;
    const SupportLayer &layer = *object.support_layers().front();
    return layer.print_z > object.print()->config().initial_layer_print_height.value + EPSILON ? nullptr : &layer;
}

static SupportOnBed support_on_bed(const PrintObject &object)
{
    const SupportLayer *layer = support_layer_on_bed(object);
    return layer == nullptr ? SupportOnBed() : support_on_bed(object, layer->support_fills);
}

// What the export multiplies the flow of the support base by on the first layer, but for the flow ratios of the print
// and of the filament, see GCode::extrusion_mm3_per_mm().
static double support_first_layer_flow_ratio(const PrintObject &object)
{
    const PrintObjectConfig &config = object.config();
    return config.set_other_flow_ratios ?
        config.support_flow_ratio.value * object.print()->default_region_config().first_layer_flow_ratio.value : 1.;
}

// An instance that prints support on the bed.
struct InstanceOnBed
{
    const PrintInstance                *instance;
    std::shared_ptr<const SupportOnBed> support;
    // The filament of the base, see base_filament().
    std::pair<int, int>                 filament;

    const PrintObject&               object() const { return *instance->print_object; }
    // The fills of the layer, by which the export looks up what the instance prints of them.
    const ExtrusionEntityCollection* layer_fills() const { return &object().support_layers().front()->support_fills; }
    BoundingBox                      box() const
    {
        BoundingBox out = support->box;
        out.translate(instance->shift);
        return out;
    }
    // Whether the solid flanges of both can print as one.
    bool prints_as(const InstanceOnBed &other) const
    {
        return support->solid->first_layer_flow == other.support->solid->first_layer_flow &&
            support_first_layer_flow_ratio(object()) == support_first_layer_flow_ratio(other.object()) &&
            object().config().raft_first_layer_density == other.object().config().raft_first_layer_density &&
            filament == other.filament;
    }
};

// The filament a layer prints the base of the support of an object with, as GCode::process_layer() chooses it, or 0 and
// the one of the interface, on which alone the choice among the filaments of the layer depends else. Both from 1.
static std::pair<int, int> base_filament(const PrintObject &object, const OrganicFlushedFilament &flushed)
{
    const auto set_or_flushed = [&](const int set, const ExtrusionRole role) {
        return set > 0 || ! flushed ? set : flushed(object, role) + 1;
    };
    if (const int base = set_or_flushed(object.config().support_filament.value, erSupportMaterial); base > 0)
        return { base, 0 };
    return { 0, set_or_flushed(object.config().support_interface_filament.value, erSupportMaterialInterface) };
}

static Polygons moved(Polygons polygons, const Point &shift)
{
    for (Polygon &polygon : polygons)
        polygon.translate(shift);
    return polygons;
}

// The solid flanges of instances reaching over each other are filled again. Those that can print as one get one outline
// and one fill, with the first of them: cut along each other, each would keep its outline between them. Any other one
// gives way to what goes first on the bed, see organic_join_flanges(), and its outline runs along that, where cut lines
// would end. What of a flange lies apart from the others, as the feet reserved in it do, stays as it is. printed gets
// what each instance prints now, and joined where that changes.
static void refill_solid_flanges(std::vector<InstanceOnBed> &printed, const bool by_object,
    OrganicJoinedFlanges &joined)
{
    // The parts of the flanges, each filled on its own, on the bed, by the instance and its entity printing them.
    struct Part
    {
        size_t      owner;
        size_t      entity;
        Polygons    area;
        BoundingBox box;
        // The first of the parts it is joined with, over those between.
        size_t      first;
    };
    std::vector<Part>        parts;
    // The lines of the base interfaces the instances print on the bed, which keep their place.
    std::vector<Polygons>    lone(printed.size());
    std::vector<BoundingBox> boxes;
    for (const InstanceOnBed &item : printed)
        boxes.push_back(item.box());
    for (size_t i = 0; i < printed.size(); ++ i) {
        // Printed one after the other, a flange is filled again only beside what stands already.
        bool meets = false, refill = false;
        for (size_t j = 0; j < printed.size() && ! refill; ++ j)
            if (j != i && boxes[i].overlap(boxes[j])) {
                meets  = true;
                refill = printed[i].support->solid && (! by_object || j < i);
            }
        if (! meets || printed[i].support->base.empty())
            continue;
        const ExtrusionEntitiesPtr &entities = printed[i].support->fills->entities;
        for (size_t k = 0; k < entities.size(); ++ k) {
            if (! refill && entities[k]->is_collection())
                continue;
            bool     base = true;
            Polygons area;
            for_each_extrusion_path(*entities[k], [&base, &area](const ExtrusionPath &path) {
                base = base && path.role() == erSupportMaterial && path.mm3_per_mm > 0.;
                path.polygons_covered_by_width(area, 0.f);
            });
            if (! base || area.empty())
                continue;
            area = moved(union_(area), printed[i].instance->shift);
            // The outline of a part and its lines make a collection, while the lines of a base interface are paths of
            // their own.
            if (! entities[k]->is_collection()) {
                append(lone[i], std::move(area));
                continue;
            }
            const BoundingBox box = get_extents(area);
            parts.push_back({ i, k, std::move(area), box, parts.size() });
        }
    }
    const auto first_of = [&parts](size_t p) {
        while (parts[p].first != p)
            p = parts[p].first;
        return p;
    };
    for (size_t p = 0; p < parts.size(); ++ p)
        for (size_t q = p + 1; q < parts.size(); ++ q) {
            const size_t a = first_of(p), b = first_of(q);
            if (! by_object && a != b && parts[p].owner != parts[q].owner && parts[p].box.overlap(parts[q].box) &&
                printed[parts[p].owner].prints_as(printed[parts[q].owner]) &&
                ! intersection(parts[p].area, parts[q].area).empty())
                parts[std::max(a, b)].first = std::min(a, b);
        }
    // What the layer above stands on the solid flange of each instance, where that is wide enough for an outline of its
    // own. A foot hardly sticks to another filament: the solid flanges of the others leave it out, and of feet of
    // different filaments that overlap, the first one takes the place, so that one of them prints there.
    std::vector<Polygons> feet(printed.size());
    const auto foreign_feet = [&](const size_t i, const BoundingBox &box, const size_t end) {
        Polygons out;
        for (size_t k = 0; k < end; ++ k)
            if (printed[k].filament != printed[i].filament && boxes[k].overlap(box))
                append(out, feet[k]);
        return out;
    };
    for (size_t i = 0; i < (by_object ? 0 : printed.size()); ++ i)
        if (const auto &layers = printed[i].object().support_layers(); printed[i].support->solid && layers.size() > 1)
            feet[i] = diff(moved(opening(to_polygons(layers[1]->support_islands),
                .75f * float(printed[i].support->solid->first_layer_flow.scaled_width())), printed[i].instance->shift),
                foreign_feet(i, boxes[i], i));
    std::map<size_t, std::vector<size_t>> groups;
    for (size_t p = 0; p < parts.size(); ++ p)
        groups[first_of(p)].push_back(p);
    // What is printed instead of the entities of an instance: all of a group with its first part.
    std::map<size_t, std::map<size_t, ExtrusionEntityCollection>> instead;
    for (const auto &[first, group] : groups) {
        const size_t             owner  = parts[first].owner;
        const InstanceOnBed     &item   = printed[owner];
        const SupportParameters &params = *item.support->solid;
        const PrintObjectConfig &config = item.object().config();
        const Flow              &flow   = params.first_layer_flow;
        const double             density = .01 * config.raft_first_layer_density.value;
        const double             width   = double(flow.scaled_width());
        BoundingBox              box;
        std::set<size_t>         owners;
        for (const size_t p : group) {
            box.merge(parts[p].box);
            owners.insert(parts[p].owner);
        }
        // What goes first there, and what the owners print beside. Of the interfaces, those of the base as well, with
        // the gaps between their lines too narrow for an outline of its own.
        Polygons before = foreign_feet(owner, box, printed.size()), beside;
        for (size_t i = 0; i < (by_object ? owner + 1 : printed.size()); ++ i)
            if (boxes[i].overlap(box)) {
                Polygons interfaces = moved(printed[i].support->interfaces, printed[i].instance->shift);
                if (i < owner || owners.count(i))
                    append(interfaces, lone[i]);
                append(owners.count(i) ? beside : before, closing(interfaces, float(.75 * width)));
                if (i < owner) {
                    // Another solid flange leaves feet out as well.
                    Polygons base = moved(printed[i].support->base, printed[i].instance->shift);
                    if (printed[i].support->solid)
                        if (const Polygons left_out = foreign_feet(i, box, printed.size()); ! left_out.empty())
                            base = diff(base, left_out);
                    append(before, std::move(base));
                }
            }
        for (size_t p = 0; p < parts.size(); ++ p)
            if (first_of(p) != first && parts[p].box.overlap(box)) {
                if (owners.count(parts[p].owner))
                    append(beside, parts[p].area);
                else if (first_of(p) < first)
                    append(before, parts[p].area);
            }
        // One that gives way to a tenth of a line or less stays.
        if (group.size() == 1 && opening(intersection(parts[first].area, before), float(.05 * width)).empty())
            continue;
        // The gaps between the lines of each, and the dents where these end, are filled as well, but not the place of a
        // thin wall of the model between them, and so are the seams between the flanges.
        const float reach = float(.5 * (width + first_layer_gap(flow, density)));
        Polygons    area;
        for (const size_t p : group) {
            const InstanceOnBed &from = printed[parts[p].owner];
            Polygons             gaps = diff(closing(parts[p].area, reach), parts[p].area);
            if (from.object().slicing_parameters().raft_layers() == 0)
                gaps = moved(widen_support_first_layer(from.object(), *from.support->solid,
                    moved(std::move(gaps), - from.instance->shift), 0.f, true), from.instance->shift);
            append(area, std::exchange(parts[p].area, {}));
            append(area, std::move(gaps));
            instead[parts[p].owner][parts[p].entity];
        }
        append(beside, std::move(before));
        area = diff(closing(area, float(.1 * width)), beside);
        // Those going later give way to all of it.
        parts[first].area = area;
        parts[first].box  = box;
        std::unique_ptr<Fill> lines(Fill::new_from_type(ipRectilinear));
        // As generate_support_toolpaths() lays the lines of the first layer.
        lines->angle   = item.object().slicing_parameters().raft_layers() > 1 ? params.raft_angle_1st_layer :
            Geometry::deg2rad(float(config.support_angle.value + 90.));
        lines->spacing = flow.spacing();
        lines->set_bounding_box(BoundingBox(Point::new_scale(-1., -1.), Point::new_scale(1., 1.)));
        ExtrusionEntityCollection &one = instead[parts[first].owner][parts[first].entity];
        fill_expolygons_with_sheath_generate_paths(one.entities, moved(std::move(area), - item.instance->shift),
            lines.get(), float(density), erSupportMaterial, flow, params, true, true);
        organic_remove_dots(one, params.support_material_flow.scaled_width());
        item.object().support_layers().front()->simplify_support_extrusion_path(one);
    }
    for (auto &[i, entities] : instead) {
        InstanceOnBed                   &item = printed[i];
        const ExtrusionEntityCollection &all  = *item.support->fills;
        ExtrusionEntityCollection        fills;
        fills.no_sort = all.no_sort;
        for (size_t k = 0; k < all.entities.size(); ++ k)
            if (const auto it = entities.find(k); it != entities.end())
                append(fills.entities, std::exchange(it->second.entities, {}));
            else
                fills.entities.emplace_back(all.entities[k]->clone());
        const auto it = joined.emplace(std::make_pair(item.layer_fills(), item.instance), std::move(fills)).first;
        item.support  = std::make_shared<const SupportOnBed>(support_on_bed(item.object(), it->second));
    }
    printed.erase(std::remove_if(printed.begin(), printed.end(),
        [](const InstanceOnBed &item) { return item.support->fills == nullptr; }), printed.end());
}

// Appends to out what an extrusion prints outside of what is taken from its role, and tells whether that is less than
// all of it. A line ends as near to what is taken as the lines of a flange do to its outline.
using TakenOnBed = std::function<const Polygons &(const ExtrusionPath &)>;
static bool append_outside(ExtrusionEntitiesPtr &out, const ExtrusionEntity &entity, const TakenOnBed &taken)
{
    bool                      cut = false;
    ExtrusionEntityCollection rest;
    if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection *>(&entity)) {
        rest.no_sort = collection->no_sort;
        for (const ExtrusionEntity *child : collection->entities)
            cut |= append_outside(rest.entities, *child, taken);
        if (cut && ! rest.empty())
            out.emplace_back(new ExtrusionEntityCollection(std::move(rest)));
    } else {
        for_each_extrusion_path(entity, [&](const ExtrusionPath &path) {
            const Polyline  axis  = path.as_polyline();
            const Polygons &place = taken(path);
            if (intersection_pl(Polylines{ axis }, place).empty()) {
                rest.append(path);
                return;
            }
            cut = true;
            const coord_t width = scaled<coord_t>(path.width);
            for (const Polyline &part : organic_split_wall_axis(axis, place, width).second)
                if (part.length() >= width)
                    rest.append(ExtrusionPath(Polyline3(part), path));
        });
        if (cut)
            append(out, std::exchange(rest.entities, {}));
    }
    if (! cut)
        out.emplace_back(entity.clone());
    return cut;
}

OrganicJoinedFlanges organic_join_flanges(const std::vector<const PrintInstance*> &ordering, const bool by_object,
    const OrganicFlushedFilament &flushed)
{
    // Only an Organic support changes, and only beside the support of another instance, of any style.
    if (ordering.size() < 2 || std::none_of(ordering.begin(), ordering.end(), [](const PrintInstance *instance) {
            return ! instance->print_object->support_layers().empty() && organic(instance->print_object->config());
        }))
        return {};
    std::map<const PrintObject*, std::shared_ptr<const SupportOnBed>> supports;
    std::vector<InstanceOnBed>                                        printed;
    for (const PrintInstance *instance : ordering) {
        auto [it, inserted] = supports.try_emplace(instance->print_object);
        if (inserted)
            it->second = std::make_shared<const SupportOnBed>(support_on_bed(*instance->print_object));
        if (it->second->fills != nullptr)
            printed.push_back({ instance, it->second, base_filament(*instance->print_object, flushed) });
    }
    OrganicJoinedFlanges joined;
    if (! by_object) {
        std::stable_partition(printed.begin(), printed.end(),
            [](const InstanceOnBed &item) { return ! item.support->organic; });
    }
    refill_solid_flanges(printed, by_object, joined);
    for (size_t i = 0; i < printed.size(); ++ i) {
        const PrintInstance *instance = printed[i].instance;
        const auto          &support  = printed[i].support;
        if (! support->organic)
            continue;
        Polygons taken_from_base, taken_from_interfaces;
        for (size_t j = 0; j < (by_object ? i : printed.size()); ++ j) {
            const auto &beside = printed[j].support;
            const Point shift  = printed[j].instance->shift - instance->shift;
            BoundingBox box    = beside->box;
            box.translate(shift);
            if (j == i || ! box.overlap(support->box))
                continue;
            const auto take = [&shift](Polygons &taken, const Polygons &place) { append(taken, moved(place, shift)); };
            take(taken_from_base, beside->interfaces);
            if (j > i)
                continue;
            take(taken_from_base, beside->base);
            take(taken_from_interfaces, beside->interfaces);
            if (by_object || ! beside->organic)
                take(taken_from_interfaces, beside->base);
        }
        if (taken_from_base.empty() && taken_from_interfaces.empty())
            continue;
        std::map<std::pair<bool, float>, Polygons> grown;
        const TakenOnBed taken = [&](const ExtrusionPath &path) -> const Polygons & {
            const bool base     = path.role() != erSupportMaterialInterface && path.role() != erIroning;
            auto [it, inserted] = grown.try_emplace({ base, path.width });
            if (inserted)
                it->second = offset(union_(base ? taken_from_base : taken_from_interfaces),
                    .4f * scaled<float>(path.width));
            return it->second;
        };
        bool                      cut = false;
        ExtrusionEntityCollection fills;
        fills.no_sort = support->fills->no_sort;
        for (const ExtrusionEntity *entity : support->fills->entities)
            cut |= append_outside(fills.entities, *entity, taken);
        if (cut) {
            // Not assigned over what is joined: the collection would not free that.
            const auto key = std::make_pair(printed[i].layer_fills(), instance);
            joined.erase(key);
            joined.emplace(key, std::move(fills));
        }
    }
    return joined;
}

std::vector<PrintBase::SlicingStatus> organic_support_warning_statuses(const Print &print)
{
    std::vector<PrintBase::SlicingStatus> statuses;
    for (const PrintObject *object : print.objects()) {
        const auto state = object->step_state_with_warnings(posSupportMaterial);
        if (state.state != PrintStateBase::DONE)
            continue;
        for (const auto &warning : state.warnings)
            if (warning.current && warning.message_id == PrintStateBase::SlicingOrganicSupportWarning)
                statuses.emplace_back(*object, posSupportMaterial, warning.message,
                    PrintStateBase::SlicingOrganicSupportWarning, warning.level);
    }
    return statuses;
}

// Drop the extrusions of a collection lying in region, most of their beads in it, and the collections left empty. Return
// whether any is dropped. The crumbs of a layer are islands of whole extrusions, but a sliver the union of the beads of the
// layer leaves apart from them, where two loops nearly touch, lies along the edge of beads it is no part of. Ironing
// goes with the contact most of its axis runs over.
static bool remove_extrusions_in(ExtrusionEntityCollection &collection, const Polygons &region)
{
    std::vector<BoundingBox> boxes;
    boxes.reserve(region.size());
    for (const Polygon &polygon : region)
        boxes.emplace_back(get_extents(polygon));
    return remove_extrusions_if(collection, [&region, &boxes](const ExtrusionEntity &entity) {
        if (entity.role() == erIroning) {
            Polylines axes;
            for_each_extrusion_path(entity, [&axes](const ExtrusionPath &path) {
                axes.emplace_back(path.as_polyline());
            });
            return 2. * total_length(intersection_pl(axes, region)) > total_length(axes);
        }
        // Most beads lie nowhere near it. The box is made point by point: that of a path along an axis has no area.
        BoundingBox box;
        double      width = 0.;
        for_each_extrusion_path(entity, [&box, &width](const ExtrusionPath &path) {
            for (const Point &point : path.as_polyline().points)
                box.merge(point);
            width = std::max(width, double(path.width));
        });
        box.offset(scale_(width) + SCALED_EPSILON);
        if (std::none_of(boxes.begin(), boxes.end(), [&box](const BoundingBox &other) { return box.overlap(other); }))
            return false;
        const Polygons material = support_material(entity);
        return 2. * area(intersection(material, region)) > area(material); }) > 0;
}

// The beads of a layer whose walls are repaired, gathered before the repair and turned into polygons only near where a
// join needs them: those of the layer, which hold the layer above and of which a route round keeps off those the repair
// leaves untouched, and those of the layer above, which a join may hold. A route round no longer than the wall it
// repairs lies within half the length of the wall of its bearings, so beads of the layer above farther from the
// tongues than half the longest wall near them play no part; an island of the layer above that a join touches may
// stand on a bead of the layer anywhere, so those are all gathered.
class WallNeighbours
{
public:
    struct Bead
    {
        Polyline    axis;
        coord_t     width;
        BoundingBox box;
        // Of a wall the repair may shorten, which it keeps only outside the tongues.
        bool        repaired;
    };

    // adrift, if set, gives the islands of the layer on nothing once the tongues are cut off, see rooted().
    WallNeighbours(const PrintObjectConfig &config, const ExtrusionEntityCollection &fills, const Polygons &region,
        const ExtrusionEntityCollection *above, const Polygons *above_covered, std::function<Polygons()> adrift = {})
        : m_region(region), m_above_covered(above_covered), m_adrift_of(std::move(adrift))
    {
        const BoundingBox tongues = get_extents(region);
        BoundingBox       near    = tongues;
        double            reach   = 0.;
        for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
            if (get_extents(path.as_polyline()).overlap(tongues))
                reach = std::max(reach, .5 * path.length() + 2. * scale_(path.width));
        });
        near.offset(reach);
        const auto gather = [&](const ExtrusionEntityCollection &collection, std::vector<Bead> &beads, bool layer) {
            for_each_extrusion_path(collection, [&](const ExtrusionPath &path) {
                if (!flat_support(config, path))
                    return;
                Polyline          axis = path.as_polyline();
                const BoundingBox box  = get_extents(axis);
                if (!layer && !box.overlap(near))
                    return;
                const bool repaired = layer && path.role() == erSupportMaterial && box.overlap(tongues) &&
                    !intersection_pl(Polylines{axis}, region).empty();
                beads.push_back({std::move(axis), coord_t(scale_(path.width)), box, repaired});
            });
        };
        gather(fills, m_layer, true);
        if (above != nullptr)
            gather(*above, m_above, false);
    }

    // What a route round of a path width wide keeps its axis out of near box: the beads kept, grown by half that width,
    // which its bead then does not overlap. The walls repaired are not kept off, as a route leaving one runs beside it
    // along the edge of what holds both, see overprints().
    Polygons avoid(const BoundingBox &box, const coord_t width) const
    {
        Polygons kept;
        for (const Bead &bead : m_layer)
            if (!bead.repaired && bead.box.overlap(box))
                append(kept, organic_bead(bead.axis, double(bead.width)));
        return kept.empty() ? Polygons() : offset(kept, .5 * double(width) - SCALED_EPSILON, jtRound, SCALED_EPSILON);
    }

    // The axes of the walls repaired near box, as far as the repair keeps them.
    Polylines walls(const BoundingBox &box) const
    {
        Polylines walls;
        for (const Bead &bead : m_layer)
            if (bead.repaired && bead.box.overlap(box))
                append(walls, diff_pl(Polylines{bead.axis}, m_region));
        return walls;
    }

    // The beads of the layer near box: those kept and, as far as the repair keeps them, those of the walls repaired.
    Polygons material(const BoundingBox &box) const
    {
        Polygons kept, walls;
        this->beads_near(box, kept, walls);
        return union_(kept, walls);
    }

    // What of polygons of the layer lies on its islands that stand on the support below once the tongues are cut off:
    // an island on nothing, which cleanup drops or the warning reports, holds nothing above it.
    Polygons rooted(Polygons polygons) const
    {
        if (polygons.empty() || !m_adrift_of)
            return polygons;
        if (!m_adrift)
            m_adrift = m_adrift_of();
        if (m_adrift->empty())
            return polygons;
        return diff(polygons, ClipperUtils::clip_clipper_polygons_with_subject_bbox(*m_adrift,
                                  get_extents(polygons).inflated(SCALED_EPSILON)));
    }

    // The islands of the layer above whose boxes overlap box, whole.
    std::vector<const ExPolygon*> above_islands(const BoundingBox &box) const
    {
        if (m_above_covered == nullptr)
            return {};
        if (!m_islands) {
            m_islands.emplace(union_ex(*m_above_covered));
            for (const ExPolygon &island : *m_islands)
                m_island_boxes.emplace_back(get_extents(island.contour));
        }
        std::vector<const ExPolygon*> near;
        for (size_t i = 0; i < m_islands->size(); ++ i)
            if (m_island_boxes[i].overlap(box))
                near.push_back(&(*m_islands)[i]);
        return near;
    }

    // The beads of the layer above whose boxes overlap box.
    std::vector<const Bead*> above_beads(const BoundingBox &box) const
    {
        std::vector<const Bead*> near;
        for (const Bead &bead : m_above)
            if (bead.box.overlap(box))
                near.push_back(&bead);
        return near;
    }

private:
    void beads_near(const BoundingBox &box, Polygons &kept, Polygons &walls) const
    {
        for (const Bead &bead : m_layer)
            if (bead.box.overlap(box)) {
                if (!bead.repaired)
                    append(kept, organic_bead(bead.axis, double(bead.width)));
                else
                    for (const Polyline &part : diff_pl(Polylines{bead.axis}, m_region))
                        append(walls, organic_bead(part, double(bead.width)));
            }
    }

    const Polygons                  &m_region;
    const Polygons                  *m_above_covered;
    std::function<Polygons()>        m_adrift_of;
    mutable std::optional<Polygons>  m_adrift;
    std::vector<Bead>                m_layer;
    std::vector<Bead>                m_above;
    mutable std::optional<ExPolygons> m_islands;
    mutable std::vector<BoundingBox> m_island_boxes;
};

// What a route round between two bearings keeps its axis out of, if anything, see WallNeighbours::avoid().
using AvoidNear = std::function<Polygons(const Point &, const Point &)>;

// What of polygons lies in box, each clipped on its own and closed along the edges of the box, an edge crossing one cut
// on it to the nearest unit: nothing of them lies outside the box, where the edges of a cut that only drops the corners
// out of it, see ClipperUtils::clip_clipper_polygons_with_subject_bbox(), may cross each other.
static Polygons clip_to_box(const Polygons &polygons, const BoundingBox &box)
{
    Clipper2Lib::Paths64 paths;
    for (const Polygon &polygon : polygons)
        if (polygon.size() >= 3 && get_extents(polygon).overlap(box)) {
            Clipper2Lib::Path64 &path = paths.emplace_back();
            path.reserve(polygon.size());
            for (const Point &point : polygon.points)
                path.emplace_back(point.x(), point.y());
        }
    Polygons clipped;
    for (const Clipper2Lib::Path64 &path :
         Clipper2Lib::RectClip(Clipper2Lib::Rect64(box.min.x(), box.min.y(), box.max.x(), box.max.y()), paths)) {
        Polygon &polygon = clipped.emplace_back();
        polygon.points.reserve(path.size());
        for (const Clipper2Lib::Point64 &point : path)
            polygon.points.emplace_back(coord_t(point.x), coord_t(point.y));
    }
    return clipped;
}

// Connect retained bearings without forbidden material or an excessive free span. A route round runs along the edge of
// the footing and of what avoid gives it to keep off, if given. A straight join only crosses that. A join reaching the
// edge of the box of its bearings grown by reach is longer than twice reach, longer than the path the bearings shorten,
// see trim_unsupported_base(), which drops it: only the footing and the legal polygons in that box are looked at,
// clipped to it, see clip_to_box(), which changes them only on the edge of the box, so that a route over what it
// changes reaches the edge too. Clipping may join two outlines along that edge, and a bearing within rounding of both
// then lies on one loop twice: each of its places on a loop is tried.
static bool connect_wall_bearings(const Point &a, const Point &b, const Polygons &whole_footing,
    const Polygons &whole_legal, const AvoidNear *avoid, bool limited, double max_bridge, double reach,
    Polyline &connection)
{
    BoundingBox box;
    box.merge(a);
    box.merge(b);
    box.offset(reach);
    const Polygons footing = clip_to_box(whole_footing, box);
    const Polygons legal   = limited ? clip_to_box(whole_legal, box) : Polygons();
    const auto safe = [&](const Polyline &axis) {
        if (!contains(footing, axis.first_point()) || !contains(footing, axis.last_point()) ||
            (limited && !diff_pl(Polylines{axis}, legal).empty()))
            return false;
        for (const Polyline &gap : diff_pl(Polylines{axis}, footing))
            if (gap.length() > max_bridge)
                return false;
        return true;
    };
    connection = Polyline(a, b);
    if (safe(connection))
        return true;
    double         shortest = std::numeric_limits<double>::max();
    const Polygons around   = limited ? intersection(footing, legal) : footing;
    const Polygons off      = avoid != nullptr ? (*avoid)(a, b) : Polygons();
    // The places of a bearing on a closed loop: the nearest point of each run of its edges within rounding of it, which
    // meet within rounding of it too, a run going on over the first point of the loop. Two edges near it that meet far
    // from it, as two outlines clipping joins, are two places.
    const auto places = [](const Point &p, const Polyline &loop) {
        std::vector<std::pair<Point, double>> found;
        bool                                  first_near = false, last_near = false;
        const Lines                           lines = loop.lines();
        for (size_t i = 0; i < lines.size(); ++ i) {
            const Point  at       = p.projection_onto(lines[i]);
            const double distance = at.distance_to(p);
            const bool   near     = distance <= 2. * SCALED_EPSILON;
            const bool   joined   = near && last_near && lines[i].a.distance_to(p) <= 2. * SCALED_EPSILON;
            if (near && !joined)
                found.emplace_back(at, distance);
            else if (joined && distance < found.back().second)
                found.back() = {at, distance};
            first_near = first_near || (i == 0 && near);
            last_near  = near;
        }
        if (first_near && last_near && found.size() > 1 && lines.front().a.distance_to(p) <= 2. * SCALED_EPSILON) {
            if (found.back().second < found.front().second)
                found.front() = found.back();
            found.pop_back();
        }
        Points points;
        for (const auto &place : found)
            points.push_back(place.first);
        return points;
    };
    for (const Polygon &boundary : to_polygons(off.empty() ? union_ex(around) : diff_ex(around, off))) {
        const Polyline loop  = boundary.split_at_first_point();
        const Points   froms = places(a, loop);
        const Points   tos   = froms.empty() ? Points() : places(b, loop);
        if (tos.empty())
            continue;
        for (Point start : froms) {
            Polyline before, after;
            loop.split_at(start, &before, &after);
            after.append(before);
            for (Point end : tos) {
                Polyline forward, backward;
                after.split_at(end, &forward, &backward);
                backward.reverse();
                for (const Polyline &route : {forward, backward}) {
                    Polyline candidate;
                    candidate.append(a);
                    candidate.append(start);
                    candidate.append(route);
                    candidate.append(b);
                    const double length = candidate.length();
                    if (length < shortest && safe(candidate)) {
                        shortest = length;
                        connection = std::move(candidate);
                    }
                }
            }
        }
    }
    return shortest < std::numeric_limits<double>::max();
}

// Clip in source order: Clipper may otherwise reorder spliced inner loops.
static bool shorten_wall_axis(const Polyline &axis, const Polygons &cut, const Polygons &footing,
    const Polygons &legal, const AvoidNear *avoid, bool limited, double max_bridge, double closure_distance,
    double reach, Polyline &result)
{
    const BoundingBox bounds = get_extents(cut);
    // The first and the last point of each connection in result.
    std::vector<std::pair<size_t, size_t>> joins;
    const auto connect = [&](const Point &to) {
        Polyline connection;
        if (!connect_wall_bearings(result.last_point(), to, footing, legal, avoid, limited, max_bridge, reach,
                connection))
            return false;
        const size_t from = result.size() - 1;
        result.append(connection);
        joins.emplace_back(from, result.size() - 1);
        return true;
    };
    const auto append_run = [&](const Polyline &part) {
        if (!result.empty() && result.last_point().distance_to(part.first_point()) > SCALED_EPSILON &&
            !connect(part.first_point()))
            return false;
        result.append(part);
        return true;
    };
    for (const Line &line : axis.lines()) {
        BoundingBox box;
        box.merge(line.a);
        box.merge(line.b);
        Polylines kept = box.overlap(bounds) ? diff_pl(Polyline(line.a, line.b), cut) : Polylines{Polyline(line.a, line.b)};
        for (Polyline &part : kept)
            if (line.a.distance_to(part.first_point()) > line.a.distance_to(part.last_point()))
                part.reverse();
        std::sort(kept.begin(), kept.end(), [&](const Polyline &one, const Polyline &two) {
            return line.a.distance_to(one.first_point()) < line.a.distance_to(two.first_point());
        });
        for (const Polyline &part : kept)
            if (!append_run(part))
                return false;
    }
    // Support walls may already carry a small seam gap. Their round bead ends
    // overlap; cutting across that seam must not turn it into an open wall.
    const bool cut_seam = result.size() > 1 &&
        (result.first_point() != axis.first_point() || result.last_point() != axis.last_point());
    const bool loop   = axis.first_point().distance_to(axis.last_point()) <= closure_distance;
    const bool closed = axis.is_closed() || (cut_seam && loop);
    if (result.size() > 1 && closed && !result.is_closed() && !connect(result.first_point()))
        return false;
    // What is left of a closed wall may go round nothing half a line wide, as a straight run does: a connection goes
    // back over it and would print it twice. The wall is left open there, at the longest one, and closed at its seam.
    // The two sides of a wall round a body wider than a line and a half lie farther apart, and it stays closed.
    if (loop && !joins.empty() &&
        opening(union_(Polygons{Polygon(result.points)}), .25f * float(closure_distance)).empty()) {
        const auto length = [&result](const std::pair<size_t, size_t> &join) {
            const auto points = result.points.begin();
            return Polyline(Points(points + join.first, points + join.second + 1)).length();
        };
        const auto [first, last] = *std::max_element(joins.begin(), joins.end(),
            [&length](const auto &one, const auto &other) { return length(one) < length(other); });
        if (length({first, last}) > closure_distance) {
            Points open(result.points.begin() + last, result.points.end());
            open.insert(open.end(), result.points.begin() + (result.is_closed() ? 1 : 0),
                result.points.begin() + first + 1);
            result = Polyline(std::move(open));
        }
    }
    return true;
}

// What trim_unsupported_base() leaves of a bead of several paths, which are plain paths, in the order they are printed:
// the paths still meeting end to end in one chain.
static std::vector<ExtrusionPaths> bead_chains(ExtrusionEntitiesPtr &&paths)
{
    std::vector<ExtrusionPaths> chains;
    for (ExtrusionEntity *&entity : paths) {
        // Owned here before anything may throw, its place in paths emptied: its owner, deleting what is left of paths,
        // finds no path deleted here.
        const std::unique_ptr<ExtrusionEntity> owned(std::exchange(entity, nullptr));
        auto &path = *static_cast<ExtrusionPath*>(owned.get());
        if (chains.empty() || chains.back().back().last_point() != path.first_point())
            chains.emplace_back();
        chains.back().push_back(std::move(path));
    }
    paths.clear();
    return chains;
}

// Appends a chain of paths to collection, one of several paths as one multi-path: the checks after a cut, and the
// warning, judge a bead as a whole, and its paths apart as beads of their own, a path no longer than it is wide as a
// dot standing only on what lies under its axis.
static void append_chain(ExtrusionEntityCollection &collection, ExtrusionPaths &&chain)
{
    if (chain.size() == 1)
        collection.append(std::move(chain.front()));
    else {
        ExtrusionMultiPath bead;
        bead.paths = std::move(chain);
        collection.append(std::move(bead));
    }
}

// What the axis of a base path of each width is trimmed by, see trim_unsupported_base(): the part of region that cuts
// it, where it stands on the footing, and where it stays within legal, if there is one.
class BaseClips {
public:
    struct Clip {
        Polygons cut;
        Polygons footing;
        Polygons legal;
    };

    BaseClips(const Polygons &region, const Polygons &footing, const Polygons *legal) :
        m_region(region), m_footing(footing), m_legal(legal), m_bounds(get_extents(region))
    {}
    // Whether region may cut the axis of the path.
    bool may_cut(const ExtrusionPath &path, const Polyline &axis) const
    {
        return path.role() == erSupportMaterial && ! path.z_contoured && get_extents(axis).overlap(m_bounds);
    }
    bool        has_legal() const { return m_legal != nullptr; }
    const Clip &of(const coord_t width)
    {
        auto [it, inserted] = m_clips.try_emplace(width);
        if (inserted)
            for (size_t part = 0; part < 3; ++ part)
                make(it->first, it->second, part);
        return it->second;
    }
    // Makes the clips of the paths region may cut, in parallel, for of().
    void prepare(const ExtrusionEntityCollection &fills)
    {
        std::vector<std::pair<const coord_t, Clip> *> missing;
        for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
            if (may_cut(path, path.as_polyline()))
                if (auto [it, inserted] = m_clips.try_emplace(coord_t(scale_(path.width))); inserted)
                    missing.emplace_back(&*it);
        });
        tbb::parallel_for(size_t(0), 3 * missing.size(), [&](const size_t i) {
            make(missing[i / 3]->first, missing[i / 3]->second, i % 3);
        });
    }

private:
    void make(const coord_t width, Clip &clip, const size_t part) const
    {
        if (part == 0)
            clip.cut = diff(m_region, offset(m_footing, .5 * double(width), jtRound, SCALED_EPSILON));
        else if (part == 1)
            clip.footing = offset(m_footing, .5 * double(width) + SCALED_EPSILON, jtRound, SCALED_EPSILON);
        else if (m_legal != nullptr)
            clip.legal = offset(*m_legal, -.5 * double(width) + SCALED_EPSILON, jtRound, SCALED_EPSILON);
    }

    const Polygons         &m_region;
    const Polygons         &m_footing;
    const Polygons         *m_legal;
    const BoundingBox       m_bounds;
    std::map<coord_t, Clip> m_clips;
};

// Shorten unsupported base axes while preserving the rooted wall and its closure, bridging no farther than
// free_span(), or with support on the build plate only, which prints no bottom interface, than a line across the gap
// of the base, routes round kept off the beads the repair leaves untouched near them, see WallNeighbours::avoid().
// Where that fails, leaves a path no shorter, or leaves more of the layer above on nothing than the other repair, more
// whole islands or as many and longer runs, or as much but runs over what it keeps of the walls it repairs where the
// other does not, the path is repaired more widely: over the beads of the layer, and with support on the build plate
// only, bridging as far as free_span().
// Kept whole, the path would hang more. A bead of several paths, each shortened on its own, is cut across the ends of
// its paths too: see join_chains below.
static size_t trim_unsupported_base(ExtrusionEntityCollection &collection, BaseClips &clips,
    const WallNeighbours &neighbours, const PrintObjectConfig &config, const coord_t base_span)
{
    ExtrusionEntityCollection original;
    collection.entities.swap(original.entities);
    ExtrusionEntityCollection result;
    size_t trimmed = 0;
    // The bearings on both sides of each stretch a cut takes out of a bead of several paths across the ends of its
    // paths, which each path shortened on its own leaves apart, connected as shorten_wall_axis() connects those of one
    // path, as wide as the narrower of the paths they end: bridging no farther than at first and kept off the beads
    // untouched near them, or else bridging as far as free_span() and over them, the two not weighed against each
    // other. The bearing of the wider path, on the edge of what holds it, lies out of what holds the narrower one by
    // half the difference of their widths: the join steps from it straight onto that edge, and from there on as the
    // narrower path would. The chains so joined make one; length is that of the bead before the cut. False where a pair
    // cannot be connected, or where the bead would get no shorter: it is kept whole.
    const auto join_chains = [&](std::vector<ExtrusionPaths> &chains, const bool closed, const double length) {
        double left = 0.;
        for (const ExtrusionPaths &chain : chains)
            for (const ExtrusionPath &path : chain)
                left += path.length();
        ExtrusionPaths joined;
        for (size_t k = 0; k < chains.size(); ++ k) {
            joined.insert(joined.end(), std::make_move_iterator(chains[k].begin()),
                std::make_move_iterator(chains[k].end()));
            const bool last = k + 1 == chains.size();
            if (last && ! closed)
                break;
            const ExtrusionPath &next = last ? joined.front() : chains[k + 1].front();
            const Point          a    = joined.back().last_point();
            const Point          b    = next.first_point();
            if (a == b)
                continue;
            const ExtrusionPath &narrow = joined.back().width <= next.width ? joined.back() : next;
            const coord_t        width  = scale_(narrow.width);
            const BaseClips::Clip &clip = clips.of(width);
            // The point of the edge of what holds the narrower path nearest a bearing out of it, a rounding within it.
            const auto onto_edge = [&clip](const Point &bearing) {
                if (contains(clip.footing, bearing))
                    return bearing;
                Point  nearest  = bearing;
                double distance = std::numeric_limits<double>::max();
                for (const Polygon &polygon : clip.footing) {
                    const Point at = polygon.point_projection(bearing);
                    if (const double to = at.distance_to(bearing); to < distance) {
                        nearest  = at;
                        distance = to;
                    }
                }
                if (nearest == bearing)
                    return bearing;
                const Vec2d inward = (nearest - bearing).cast<double>() * (double(SCALED_EPSILON) / distance);
                return Point(nearest + inward.cast<coord_t>());
            };
            const Point     on_a     = onto_edge(a);
            const Point     on_b     = onto_edge(b);
            const double    reach    = .5 * (length - left) + double(width);
            const AvoidNear keep_off = [&](const Point &from, const Point &to) {
                BoundingBox box;
                box.merge(from);
                box.merge(to);
                box.offset(reach);
                return neighbours.avoid(box, width);
            };
            const double span  = free_span(config, base_span, double(width));
            const double first = config.support_on_build_plate_only ? double(base_span) + double(width) : span;
            // The steps onto the edge bridge no farther than the join may, and stay within legal.
            Polylines steps;
            if (on_a != a)
                steps.emplace_back(a, on_a);
            if (on_b != b)
                steps.emplace_back(on_b, b);
            const auto too_long = [span](const Polyline &step) { return step.length() > span; };
            if (std::any_of(steps.begin(), steps.end(), too_long) ||
                (clips.has_legal() && ! diff_pl(steps, clip.legal).empty()))
                return false;
            Polyline connection;
            if (! connect_wall_bearings(on_a, on_b, clip.footing, clip.legal, &keep_off, clips.has_legal(), first,
                    reach, connection) &&
                ! connect_wall_bearings(on_a, on_b, clip.footing, clip.legal, nullptr, clips.has_legal(), span, reach,
                    connection))
                return false;
            if (on_a != a)
                connection.points.insert(connection.points.begin(), a);
            if (on_b != b)
                connection.points.push_back(b);
            left += connection.length();
            ExtrusionPath join(Polyline3(std::move(connection)), narrow);
            joined.push_back(std::move(join));
        }
        if (length - left <= SCALED_EPSILON)
            return false;
        chains.clear();
        if (! joined.empty())
            chains.push_back(std::move(joined));
        return true;
    };
    for (ExtrusionEntity *&entity : original.entities) {
        if (entity->is_collection()) {
            auto &nested = *static_cast<ExtrusionEntityCollection*>(entity);
            trimmed += trim_unsupported_base(nested, clips, neighbours, config, base_span);
            if (!nested.empty())
                result.entities.push_back(entity);
            else
                delete entity;
            entity = nullptr;
            continue;
        }
        ExtrusionEntityCollection parts;
        bool    cut    = false;
        size_t  paths  = 0;
        double  length = 0.;
        coord_t front = 0, back = 0;
        for_each_extrusion_path(*entity, [&](const ExtrusionPath &path) {
            back = scale_(path.width);
            if (paths ++ == 0)
                front = back;
            length += path.length();
            const Polyline axis = path.as_polyline();
            if (! clips.may_cut(path, axis)) {
                parts.append(path);
                return;
            }
            const coord_t          width = scale_(path.width);
            const BaseClips::Clip &clip  = clips.of(width);
            if (intersection_pl(Polylines{axis}, clip.cut).empty()) {
                parts.append(path);
                return;
            }
            // A route round no longer than the path lies within half its length of its bearings, within reach of
            // them with a line to spare.
            const double    reach    = .5 * axis.length() + double(width);
            bool            avoided  = false;
            const AvoidNear keep_off = [&](const Point &a, const Point &b) {
                BoundingBox box;
                box.merge(a);
                box.merge(b);
                box.offset(reach);
                Polygons off = neighbours.avoid(box, width);
                avoided = avoided || !off.empty();
                return off;
            };
            // Whether the joins of a repair run over what it keeps of the walls it repairs for longer than a line,
            // their axes within half a line of the axes of those walls but where they meet them: they would print
            // that much twice. Running beside a wall, a join overlaps its bead by half a line at most, as it does
            // leaving it.
            const auto overprints = [&](const Polyline &joined) {
                const Polylines joins =
                    diff_pl(Polylines{joined}, offset(Polylines{axis}, 2.f * float(SCALED_EPSILON)));
                if (joins.empty())
                    return false;
                BoundingBox box = get_extents(joins);
                box.offset(double(width));
                const Polylines walls = neighbours.walls(box);
                if (walls.empty())
                    return false;
                Polygons ends;
                for (const Polyline &join : joins)
                    for (const Point &end : {join.first_point(), join.last_point()}) {
                        Polygon disc = make_circle(.5 * double(width) + scaled<double>(.005), SCALED_EPSILON);
                        disc.translate(end);
                        ends.push_back(std::move(disc));
                    }
                double over = 0.;
                for (const Polyline &part :
                     intersection_pl(joins, diff(offset(walls, .5f * float(width) - scaled<float>(.005)), ends)))
                    over += part.length();
                return over > double(width);
            };
            const auto shortened = [&](const double max_bridge, const AvoidNear *avoid, Polyline &joined) {
                return shorten_wall_axis(axis, clip.cut, clip.footing, clip.legal, avoid, clips.has_legal(), max_bridge,
                           double(width), reach, joined) &&
                    axis.length() - joined.length() > SCALED_EPSILON;
            };
            // What of the layer above the beads of one path hold that those of the other, with the rest of the layer,
            // leave on nothing: the islands touching the first but neither of the others, see floating_islands(), and
            // the length of the runs of beads within reach of the first but of neither of the others, see bead_reach(),
            // each longer than its bead is wide. The rest of the layer holds only where it stands on the support below,
            // see WallNeighbours::rooted(), and what holds an island may lie far from the path.
            struct Left
            {
                size_t islands = 0;
                double runs    = 0.;
                bool   none() const { return islands == 0 && runs == 0.; }
                // More whole islands on nothing, or as many and longer runs, by more than rounding.
                bool   more(const Left &other) const
                {
                    return islands != other.islands ? islands > other.islands :
                                                      runs > other.runs + scaled<double>(.001);
                }
            };
            const auto holds_more = [&](const Polyline &one, const Polyline &other) {
                Left           left;
                const Polygons beads = organic_bead(one, double(width));
                BoundingBox    box   = get_extents(beads);
                box.offset(2. * double(width));
                const std::vector<const ExPolygon*>             islands = neighbours.above_islands(box);
                const std::vector<const WallNeighbours::Bead*> above   = neighbours.above_beads(box);
                if (islands.empty() && above.empty())
                    return left;
                const Polygons theirs  = organic_bead(other, double(width));
                const Polygons rest    = union_(theirs, neighbours.rooted(neighbours.material(box)));
                const Polygons on_one  = offset(beads, footing_reach());
                const Polygons on_rest = offset(rest, footing_reach());
                for (const ExPolygon *island : islands) {
                    const Polygons shape = to_polygons(*island);
                    if (intersection(shape, on_one).empty() || !intersection(shape, on_rest).empty())
                        continue;
                    BoundingBox whole = get_extents(island->contour);
                    whole.offset(2. * double(width));
                    if (intersection(shape, offset(union_(theirs, neighbours.rooted(neighbours.material(whole))),
                                                footing_reach())).empty())
                        ++ left.islands;
                }
                std::map<coord_t, std::pair<Polygons, Polygons>> reach;
                for (const WallNeighbours::Bead *bead : above) {
                    auto [it, inserted] = reach.try_emplace(bead->width);
                    if (inserted)
                        it->second = { bead_reach(beads, double(bead->width)), bead_reach(rest, double(bead->width)) };
                    for (const Polyline &run :
                         diff_pl(intersection_pl(Polylines{bead->axis}, it->second.first), it->second.second))
                        if (run.length() > double(bead->width))
                            left.runs += run.length();
                }
                return left;
            };
            const double span  = free_span(config, base_span, double(width));
            const double first = config.support_on_build_plate_only ? double(base_span) + double(width) : span;
            Polyline     repaired;
            bool         shorter = shortened(first, &keep_off, repaired);
            // The other repair differs only where it may bridge farther or run over the beads kept. It is taken where
            // the first fails or leaves more of the layer above on nothing, whole islands counting before runs, and,
            // leaving as much, where the first prints over the walls it keeps and it does not. Else the first stays, as
            // the path kept whole would hang, and the layer above left on nothing too.
            if (Polyline across; (span > first || avoided) && shortened(span, nullptr, across)) {
                bool take = !shorter;
                if (!take) {
                    const Left gain    = holds_more(across, repaired);
                    const auto cleaner = [&] { return overprints(repaired) && !overprints(across); };
                    if (!gain.none()) {
                        const Left loss = holds_more(repaired, across);
                        take = gain.more(loss) || (!loss.more(gain) && cleaner());
                    } else
                        take = cleaner() && holds_more(repaired, across).none();
                }
                if (take) {
                    repaired = std::move(across);
                    shorter  = true;
                }
            }
            if (!shorter) {
                parts.append(path);
                return;
            }
            cut = true;
            if (repaired.size() > 1)
                parts.append(ExtrusionPath(Polyline3(std::move(repaired)), path));
        });
        if (cut && paths > 1) {
            std::vector<ExtrusionPaths> chains = bead_chains(std::move(parts.entities));
            // Closed as shorten_wall_axis() closes a path: where its ends meet, or where the round caps of its ends
            // touch, see varying_bead_hanging_runs(), and the cut crosses its seam.
            const Point first = entity->first_point(), last = entity->last_point();
            const bool  cut_seam = ! chains.empty() &&
                (chains.front().front().first_point() != first || chains.back().back().last_point() != last);
            const bool  closed = entity->is_loop() || first == last ||
                (cut_seam && first.distance_to(last) <= .5 * double(front + back));
            cut = join_chains(chains, closed, length);
            // Joined, they make one chain, or none where the cut leaves nothing of the bead.
            if (cut && ! chains.empty())
                append_chain(result, std::move(chains.front()));
        } else if (cut)
            result.append(std::move(parts.entities));
        if (cut) {
            ++trimmed;
            delete entity;
        } else
            result.entities.push_back(entity);
        entity = nullptr;
    }
    collection.entities.swap(result.entities);
    return trimmed;
}

// A bead of a support layer: its paths printed flat with some flow, which hold the support above.
struct FlatBead {
    const ExtrusionEntity  *entity = nullptr;
    std::vector<BeadPiece>  pieces;
    BoundingBox             box;            // Of its material.
    double                  length  = 0.;
    coord_t                 width   = 0;    // Of its widest path.
    bool                    base    = true; // Whether all of it prints as base.
    bool                    dropped = false;
    double                  hangs   = 0.;   // How much of the axis of a stub lies over nothing.
    Polygons                bared;          // Of a stub dropped, what goes with it, see find_bared().
    size_t                  order   = std::numeric_limits<size_t>::max(); // Of a stub dropped, which it is judged in.

    // A stub is short enough for the wall over it to do without it.
    bool stub() const { return length <= 3. * double(width); }
    bool dot() const { return length <= double(width); }

    // The stretches of the bead near box, of the segments whose beads may reach into it.
    std::vector<PiecedBead> near(const BoundingBox &box) const
    {
        std::vector<PiecedBead> out;
        bool                    goes_on = false;
        for (const BeadPiece &piece : pieces) {
            const BoundingBox wide  = box.inflated(piece.width / 2 + SCALED_EPSILON);
            bool              first = true;
            goes_on = goes_on && out.back().axis.last_point() == piece.axis.first_point();
            for (size_t k = 0; k + 1 < piece.axis.size(); ++ k) {
                const Point &from = piece.axis.points[k], &to = piece.axis.points[k + 1];
                BoundingBox  segment;
                segment.merge(from);
                segment.merge(to);
                if (! wide.overlap(segment)) {
                    goes_on = false;
                    continue;
                }
                if (! goes_on)
                    out.emplace_back().axis.points.push_back(from);
                if (! goes_on || first)
                    out.back().pieces.push_back(BeadPiece{ Polyline(Points{ from }), piece.width });
                out.back().axis.points.push_back(to);
                out.back().pieces.back().axis.points.push_back(to);
                goes_on = true;
                first   = false;
            }
        }
        return out;
    }
    Polygons material_near(const BoundingBox &box) const
    {
        Polygons out;
        for (const PiecedBead &stretch : this->near(box))
            for (const BeadPiece &piece : stretch.pieces)
                append(out, organic_bead(piece.axis, double(piece.width)));
        return out;
    }
    // How much of its axis near box lies over nothing but footing, which may reach far beyond it.
    double over_nothing(const BoundingBox &box, const Polygons &footing) const
    {
        const std::vector<PiecedBead> stretches = this->near(box);
        if (stretches.empty())
            return 0.;
        // Point by point: get_extents() leaves out the box of a path along an axis, which has no area.
        BoundingBox around;
        for (const PiecedBead &stretch : stretches)
            for (const Point &point : stretch.axis.points)
                around.merge(point);
        const Polygons near_footing = organic_outlines_into_box(footing, around.inflated(SCALED_EPSILON));
        double         out          = 0.;
        for (const PiecedBead &stretch : stretches)
            for (const BeadPiece &piece : stretch.pieces)
                out += total_length(diff_pl(Polylines{ piece.axis }, near_footing));
        return out;
    }
    Point front() const { return pieces.front().axis.first_point(); }
    Point back() const { return pieces.back().axis.last_point(); }
    // Closed on itself where the round caps of its ends touch, see varying_bead_hanging_runs().
    bool closed() const
    {
        return front().distance_to(back()) <= .5 * double(pieces.front().width + pieces.back().width);
    }
    // Whether at least half of its axis lies over footing.
    bool stands(const Polygons &footing) const { return 2. * over_nothing(box, footing) <= length; }
};

static std::vector<FlatBead> flat_beads(const ExtrusionEntityCollection &fills, const PrintObjectConfig &config)
{
    std::vector<FlatBead> beads;
    for_each_bead(fills, [&beads, &config](const ExtrusionEntity &entity) {
        FlatBead bead;
        bead.entity = &entity;
        for_each_extrusion_path(entity, [&bead, &config](const ExtrusionPath &path) {
            const bool flat = flat_support(config, path);
            bead.base       = bead.base && flat && path.role() == erSupportMaterial;
            BeadPiece piece{ path.as_polyline(), coord_t(scale_(path.width)) };
            if (! flat || piece.axis.size() < 2)
                return;
            // Point by point: get_extents() leaves out the box of a path along an axis, which has no area.
            for (const Point &point : piece.axis.points)
                bead.box.merge(point);
            bead.length += piece.axis.length();
            bead.width   = std::max(bead.width, piece.width);
            bead.pieces.emplace_back(std::move(piece));
        });
        if (bead.pieces.empty())
            return;
        bead.box.offset(.5 * double(bead.width) + SCALED_EPSILON);
        beads.emplace_back(std::move(bead));
    });
    return beads;
}

// Whether the model lies within the top Z distance over a shape of a support layer, which it may be the contact for.
// margin is the height of the thickest layer of the object.
static bool under_model(const PrintObject &object, const SupportLayer &layer, const Polygons &shape,
    const double margin)
{
    const double      top = layer.print_z + object.slicing_parameters().gap_support_object + margin;
    const BoundingBox box = get_extents(shape);
    for (const Layer *model_layer : object.layers()) {
        if (model_layer->bottom_z() > top + EPSILON)
            break;
        if (model_layer->bottom_z() < layer.print_z - EPSILON)
            continue;
        for (size_t k = 0; k < model_layer->lslices.size(); ++ k)
            if (slice_box(*model_layer, k).overlap(box) &&
                ! intersection(shape, to_polygons(model_layer->lslices[k])).empty())
                return true;
    }
    return false;
}

// Runs task(k) for each k below before.size(), side by side, but each only after those that before[k] lists, which must
// not wait for one another in a ring.
template<typename Task> static void parallel_in_order(const std::vector<std::vector<size_t>> &before, const Task &task)
{
    std::vector<std::vector<size_t>> after(before.size());
    std::vector<std::atomic<size_t>> waits(before.size());
    std::vector<size_t>              ready;
    for (size_t k = 0; k < before.size(); ++ k) {
        waits[k] = before[k].size();
        if (before[k].empty())
            ready.push_back(k);
        for (const size_t other : before[k])
            after[other].push_back(k);
    }
    tbb::parallel_for_each(ready.begin(), ready.end(), [&](const size_t k, tbb::feeder<size_t> &feeder) {
        task(k);
        for (const size_t other : after[k])
            if (waits[other].fetch_sub(1) == 1)
                feeder.add(other);
    });
}

// Where a corner of a hollow body comes out past the wall below, it is at first too narrow for the wall to go round
// it, and prints as a stub beside the wall, a line or three long, most of it over nothing: a loose piece that the
// wall going round the corner a few layers higher does without. So a stub of the base, no longer than three of its
// widths, beside a bead longer than three of its own or a stub so dropped, less than half of whose axis lies over the
// material below, is dropped, and in turn the stub over it that stood on it, and so is a dot, a stub no longer than it
// is wide, whatever it lies on. A stub held at both ends stays, a dot only where other beads go on from both, one
// carrying an interface or the model, and one that the beads staying on the layer above need, not to hang in its place:
// without it one of them would hang, see bead_hanging_runs(), or lie over nothing for longer
// than one and a half widths of the stub, or a stub would stand by less than half, or more of them than of the stub
// itself would lie over nothing. What went for lying beside such a stub stays gone unless it is needed as well. What a
// stub hangs over is judged going up, where the stubs below are gone, and what needs it going down, where what stays
// above is known. covered, the material of each layer, is brought up to date, with materials, what is kept of it.
// Returns how many are dropped.
static size_t drop_hanging_stubs(PrintObject &object, std::vector<Polygons> &covered,
    std::vector<OrganicLayerMaterial> &materials, ModelFootprints &model, const coord_t base_span,
    const double contact_margin)
{
    const PrintObjectConfig &config     = object.config();
    const SupportLayerPtrs  &layers     = object.support_layers();
    const bool               plate_only = config.support_on_build_plate_only;
    std::vector<std::vector<FlatBead>> beads(layers.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, layers.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i)
            beads[i] = flat_beads(layers[i]->support_fills, config);
    });
    // The layers right below each, see support_below(), and right above it.
    std::vector<std::vector<size_t>> below(layers.size()), above(layers.size());
    for (size_t i = 0; i < layers.size(); ++ i) {
        const coordf_t bottom = layers[i]->print_z - layers[i]->height;
        for (size_t j = i; j -- > 0 && layers[j]->print_z > bottom - EPSILON;)
            if (layers[j]->print_z < bottom + EPSILON) {
                below[i].push_back(j);
                above[j].push_back(i);
            }
    }
    // What lies below a layer: the support, still with the stubs that were dropped, which footing_near() takes out, and
    // the model, where the support may stand on it.
    // Made by the first stub that asks for it, the model once a bead stands on nothing else, and kept while others may.
    struct Under {
        std::once_flag      support_made, model_made;
        NearPolygons        support, model;
        std::atomic<size_t> asked { 0 };
    };
    const auto support_under = [&](const size_t i, Under &lies) -> const NearPolygons & {
        std::call_once(lies.support_made, [&]() {
            for (const size_t j : below[i])
                lies.support.append(covered[j]);
        });
        return lies.support;
    };
    const auto model_under = [&](const size_t i, Under &lies) -> const NearPolygons & {
        std::call_once(lies.model_made, [&]() { lies.model.append(model_footing(object, i, model, nullptr)); });
        return lies.model;
    };
    const auto done_with = [](Under &lies) {
        if (lies.asked.fetch_sub(1) == 1) {
            lies.support = {};
            lies.model   = {};
        }
    };
    // Whether the model may hold a bead of layer i within box. Finding all of the footing of the model takes long, and
    // where its slices bound what it prints, see ModelFootprints::watched, there is none of it away from them.
    const double gap        = model_footing_gap(object);
    const auto   model_near = [&](const size_t i, const BoundingBox &box) {
        const double bottom = layers[i]->print_z - layers[i]->height;
        return model.watched == nullptr || model_slices_near(object, Polygons{ box.polygon() },
            bottom - gap - EPSILON, bottom + EPSILON, model.near_margin);
    };
    const auto cut_near = [](const NearPolygons &from, const BoundingBox &box) {
        return organic_footing_near_box(from, box, footing_reach(), DefaultJoinType);
    };
    // What of a stub dropped goes with it, but for what other stubs of the base cover, see footing_near(). Only those
    // may go too, so what all other beads of the layer cover of it is found once, not for each stub judged near it.
    const auto find_bared = [&](FlatBead &stub, const size_t i) {
        // Grown a little, or a rim of the stub is left where its outline is not rounded as that of the layer is.
        const Polygons    gone  = offset(stub.material_near(stub.box), 10.f * float(SCALED_EPSILON));
        const BoundingBox where = get_extents(gone);
        Polygons          held;
        for (const FlatBead &bead : beads[i])
            if (! (bead.base && bead.stub()) && bead.box.overlap(where))
                append(held, bead.material_near(where));
        stub.bared = diff(gone, held);
    };
    // What holds layer i near box, grown as LayerFooting grows it: near, the support below cut there, without the stubs
    // dropped, but for kept, and the model where it is given. For a stub being judged, those judged after it still
    // count as dropped.
    const auto footing_near = [&](const size_t i, const BoundingBox &box, Polygons near, const NearPolygons *model,
                                  const FlatBead *kept, const FlatBead *judged) {
        const auto left_out = [kept, judged](const FlatBead &bead) {
            return &bead != kept && ((judged != nullptr && bead.order >= judged->order &&
                bead.order != std::numeric_limits<size_t>::max()) || bead.dropped);
        };
        Polygons                 gone, held;
        // The boxes of the stubs, not of what goes with them, which reaches farther: whether a stub out of them is
        // dropped may not be known yet.
        std::vector<BoundingBox> places;
        for (const size_t j : below[i])
            for (const FlatBead &bead : beads[j])
                if (bead.box.overlap(box) && left_out(bead) && ! bead.bared.empty()) {
                    append(gone, bead.bared);
                    places.push_back(bead.box);
                }
        if (! gone.empty()) {
            const BoundingBox where = get_extents(gone);
            const auto        there = [&places](const BoundingBox &other) {
                return std::any_of(places.begin(), places.end(),
                    [&other](const BoundingBox &place) { return place.overlap(other); });
            };
            // Of its own layer only other stubs of the base are left to take out of what goes with a stub, see
            // find_bared().
            const bool        one   = below[i].size() == 1;
            for (const size_t j : below[i])
                for (const FlatBead &bead : beads[j])
                    if ((! one || (bead.base && bead.stub())) && there(bead.box) && ! left_out(bead))
                        append(held, bead.material_near(where));
            near = diff(near, held.empty() ? gone : diff(gone, held));
        }
        if (model != nullptr)
            append(near, cut_near(*model, box));
        return offset(near, footing_reach());
    };
    // The length of the runs of a bead near box that hang, see run_hangs().
    const auto hanging = [&](const FlatBead &bead, const BoundingBox &box, const Polygons &footing) {
        NearPolygons near;
        near.append(footing);
        std::map<coord_t, Polygons> reaches;
        const auto reach = [&reaches, &footing](const coord_t width) -> const Polygons & {
            auto [it, inserted] = reaches.try_emplace(width);
            if (inserted)
                it->second = bead_reach(footing, double(width));
            return it->second;
        };
        const auto reach_near = [&near](const coord_t width, const Polyline &path, const coord_t around) {
            return bead_reach_near(near, width, path, around);
        };
        // Mostly none of it hangs, which the reach of its narrowest path tells.
        std::vector<PiecedBead> stretches = bead.near(box);
        AxesOutsideReach        outside;
        for (const PiecedBead &stretch : stretches)
            for (const BeadPiece &piece : stretch.pieces)
                outside.add(piece.axis, piece.width);
        outside.clip(reach);
        double length = 0.;
        for (PiecedBead &stretch : stretches)
            if (outside.mark_held(stretch.pieces))
                for (const BeadRun &run : bead_hanging_runs(stretch.pieces, stretch.axis, reach, reach_near,
                         [&](const double width) { return free_span(config, base_span, width); }))
                    length += run.axis.length();
        return length;
    };
    // Going up, the stubs of a layer near one another are judged together, as one may go for lying beside another that
    // went, after those of the layers below that lie near them, and all others side by side.
    struct Group {
        size_t                 layer;
        std::vector<FlatBead*> stubs;
    };
    std::vector<std::vector<Group>>  groups_of(layers.size());
    // Of each bead of a layer, its group among those of the layer, if it is a stub to judge.
    constexpr size_t                 none = std::numeric_limits<size_t>::max();
    std::vector<std::vector<size_t>> group_of(layers.size());
    const auto                       around_stub = [](const FlatBead &stub) {
        return stub.box.inflated(coord_t(footing_reach()));
    };
    tbb::parallel_for(size_t(object.slicing_parameters().raft_layers()), std::max(layers.size(),
        size_t(object.slicing_parameters().raft_layers())), [&](const size_t i) {
        group_of[i].assign(beads[i].size(), none);
        if (layers[i]->print_z - layers[i]->height < EPSILON)
            return;
        std::vector<size_t> open;
        for (size_t k = 0; k < beads[i].size(); ++ k) {
            if (! beads[i][k].base || ! beads[i][k].stub() || group_of[i][k] != none)
                continue;
            const size_t group = groups_of[i].size();
            groups_of[i].push_back({ i, {} });
            group_of[i][k] = group;
            open.push_back(k);
            while (! open.empty()) {
                const BoundingBox around = around_stub(beads[i][open.back()]);
                open.pop_back();
                for (size_t other = k + 1; other < beads[i].size(); ++ other)
                    if (group_of[i][other] == none && beads[i][other].base && beads[i][other].stub() &&
                        beads[i][other].box.overlap(around)) {
                        group_of[i][other] = group;
                        open.push_back(other);
                    }
            }
        }
        // In the order the layer prints them.
        for (size_t k = 0; k < beads[i].size(); ++ k)
            if (group_of[i][k] != none)
                groups_of[i][group_of[i][k]].stubs.push_back(&beads[i][k]);
    });
    std::vector<Group>  groups;
    std::vector<size_t> first_group(layers.size());
    std::vector<Under>  under(layers.size());
    for (size_t i = 0; i < layers.size(); ++ i) {
        first_group[i] = groups.size();
        under[i].asked = groups_of[i].size();
        std::move(groups_of[i].begin(), groups_of[i].end(), std::back_inserter(groups));
    }
    std::vector<std::vector<size_t>> before(groups.size());
    tbb::parallel_for(size_t(0), groups.size(), [&](const size_t g) {
        // The stubs below that footing_near() asks for: those within the box of one judged, and those beside them.
        const auto each_below = [&](const BoundingBox &box, const auto &fn) {
            for (const size_t j : below[groups[g].layer])
                for (size_t k = 0; k < group_of[j].size(); ++ k)
                    if (group_of[j][k] != none && beads[j][k].box.overlap(box))
                        fn(beads[j][k], first_group[j] + group_of[j][k]);
        };
        for (const FlatBead *stub : groups[g].stubs) {
            BoundingBox where = stub->box;
            each_below(stub->box, [&where](const FlatBead &bead, size_t) { where.merge(bead.box); });
            where.offset(SCALED_EPSILON);
            each_below(where, [&](const FlatBead &, const size_t other) { before[g].push_back(other); });
        }
        sort_remove_duplicates(before[g]);
    });
    parallel_in_order(before, [&](const size_t g) {
        throw_if_canceled(object);
        const size_t        i     = groups[g].layer;
        const SupportLayer &layer = *layers[i];
        // What holds the layer near box, with the model where it may hold a bead there.
        const auto footing = [&](const BoundingBox &box, const bool with_model) {
            return footing_near(i, box, cut_near(support_under(i, under[i]), box),
                with_model && model_near(i, box) ? &model_under(i, under[i]) : nullptr, nullptr, nullptr);
        };
        // Drops a loose stub. One beside other stubs only, which may go themselves, waits for them in stubs.
        std::vector<FlatBead*> stubs;
        const auto drop = [&](FlatBead &stub) {
            const Polygons    material = offset(union_(stub.material_near(stub.box)), footing_reach());
            const BoundingBox around   = around_stub(stub);
            const auto        meets    = [&around, &material](const FlatBead &bead) {
                return bead.box.overlap(around) && ! intersection(material, bead.material_near(around)).empty();
            };
            // The stubs away from this one are judged at the same time: whether one is dropped is not to be read.
            if (std::none_of(beads[i].begin(), beads[i].end(), [&around, &meets](const FlatBead &bead) {
                    return bead.box.overlap(around) && (! bead.stub() || bead.dropped) && meets(bead); })) {
                stubs.push_back(&stub);
                return false;
            }
            const auto hangs = [&](const bool with_model) {
                stub.hangs = stub.over_nothing(stub.box, footing(stub.box, with_model));
                return 2. * stub.hangs > stub.length;
            };
            const bool loose = hangs(false);
            if (! loose && ! stub.dot())
                return false;
            const auto contact = [&](const size_t j) {
                return std::any_of(beads[j].begin(), beads[j].end(),
                    [&meets](const FlatBead &bead) { return ! bead.base && meets(bead); });
            };
            if (std::any_of(above[i].begin(), above[i].end(), contact) ||
                under_model(object, layer, material, contact_margin))
                return false;
            // The model below the layer takes the longest to find, so it is asked for last.
            if (loose && ! plate_only && ! hangs(true) && ! stub.dot())
                return false;
            // Held at both ends, it is no loose piece: each lies over what is below, or by it with some of the stub in
            // the air between, or a bead that is not dropped here goes on from it, up to a seam off. A dot has no ends
            // to lie on anything.
            Polylines bare, in_air;
            if (! stub.dot()) {
                const Polygons held  = footing(stub.box, ! plate_only);
                const Polygons reach = bead_reach(held, double(stub.width));
                for (const BeadPiece &piece : stub.pieces) {
                    append(bare, diff_pl(Polylines{ piece.axis }, held));
                    append(in_air, diff_pl(Polylines{ piece.axis }, reach));
                }
            }
            const auto held_at = [&](const Point &end) {
                const auto ends = [&end](const Polylines &parts) {
                    return std::any_of(parts.begin(), parts.end(),
                        [&end](const Polyline &part) { return part.first_point() == end || part.last_point() == end; });
                };
                const auto goes_on = [&stub, &end](const FlatBead &bead) {
                    return ! (bead.base && bead.stub()) && std::min((bead.front() - end).cast<double>().norm(),
                        (bead.back() - end).cast<double>().norm()) <= .2 * double(stub.width);
                };
                return (! stub.dot() && (! ends(bare) || (! in_air.empty() && ! ends(in_air)))) ||
                    std::any_of(beads[i].begin(), beads[i].end(), goes_on);
            };
            if (held_at(stub.front()) && held_at(stub.back()))
                return false;
            find_bared(stub, i);
            return stub.dropped = true;
        };
        bool gone = false;
        for (FlatBead *stub : groups[g].stubs)
            gone |= drop(*stub);
        while (std::exchange(gone, false))
            for (FlatBead *stub : std::exchange(stubs, {}))
                gone |= drop(*stub);
        done_with(under[i]);
    });
    // The stubs dropped, in the order they are judged in: going down, and along each layer. A stub is judged by the
    // beads on the layers above it near it, and by the stubs beside it those stand on, all of them dropped but those
    // judged before it to stay: it waits for the ones of these that lie near, and the others are judged side by side.
    struct Judged {
        FlatBead           *stub;
        size_t              layer;
        // Wide enough for a run that hangs without the stub to show as such, and for the whole of a stub over it.
        BoundingBox         near;
    };
    std::vector<Judged>              judged;
    std::vector<std::vector<size_t>> of_layer(layers.size());
    // How many stubs are judged by what lies below a layer.
    std::vector<size_t>              asked(layers.size(), 0);
    for (size_t i = layers.size(); i -- > 0;)
        for (FlatBead &stub : beads[i])
            if (stub.dropped) {
                stub.order = judged.size();
                of_layer[i].push_back(judged.size());
                judged.push_back({ &stub, i, stub.box.inflated(4 * stub.width) });
                for (const size_t j : above[i])
                    ++ asked[j];
            }
    if (judged.empty())
        return 0;
    before.assign(judged.size(), {});
    tbb::parallel_for(size_t(0), judged.size(), [&](const size_t k) {
        const Judged &at = judged[k];
        for (const size_t j : above[at.layer]) {
            for (const size_t other : of_layer[j])
                if (judged[other].stub->box.overlap(at.stub->box))
                    before[k].push_back(other);
            // Those the beads of layer j stand on there, and those beside them, see footing_near().
            BoundingBox where = at.near;
            for (const size_t l : below[j])
                for (const size_t other : of_layer[l])
                    if (judged[other].stub->box.overlap(at.near))
                        where.merge(judged[other].stub->box);
            where.offset(SCALED_EPSILON);
            for (const size_t l : below[j])
                for (const size_t other : of_layer[l])
                    if (other < k && judged[other].stub->box.overlap(where))
                        before[k].push_back(other);
        }
        sort_remove_duplicates(before[k]);
    });
    std::vector<Under> unders(layers.size());
    for (size_t i = 0; i < layers.size(); ++ i)
        unders[i].asked = asked[i];
    // How many stubs are being judged: few where they wait for one another.
    std::atomic<int> judging{ 0 };
    const auto       stays = [&](const Judged &at) {
        const size_t      i     = at.layer;
        const FlatBead   &stub  = *at.stub;
        const BoundingBox near  = at.near;
        const BoundingBox place = stub.box.inflated(2 * stub.width);
        // The longest run of a bead over nothing at the place of the stub, a closed one going on across its seam.
        const auto        longest = [&place](const FlatBead &bead, const Polygons &footing) {
            double         out = 0., across = 0.;
            const Polygons near_footing = organic_outlines_into_box(footing, place.inflated(SCALED_EPSILON));
            for (const PiecedBead &stretch : bead.near(place))
                for (const Polyline &run :
                     diff_pl(intersection_pl(Polylines{ stretch.axis }, Polygons{ place.polygon() }), near_footing)) {
                    out = std::max(out, run.length());
                    for (const Point &end : { bead.front(), bead.back() })
                        if (run.first_point() == end || run.last_point() == end) {
                            across += run.length();
                            break;
                        }
                }
            return bead.closed() ? std::max(out, across) : out;
        };
        // Whether the axis of a bead comes there at all: the box of a wall round a body holds most stubs in it.
        const auto        comes = [wide = place.inflated(SCALED_EPSILON)](const FlatBead &bead) {
            return std::any_of(bead.pieces.begin(), bead.pieces.end(), [&wide](const BeadPiece &piece) {
                for (size_t k = 0; k + 1 < piece.axis.size(); ++ k)
                    if (Line segment(piece.axis.points[k], piece.axis.points[k + 1]); segment.clip_with_bbox(wide))
                        return true;
                return false;
            });
        };
        // What of the support below each layer above lies near the stub, cut there once.
        std::map<size_t, Polygons> support_near;
        const auto        support_below = [&](const size_t j) -> const Polygons & {
            auto [support, inserted] = support_near.try_emplace(j);
            if (inserted)
                support->second = cut_near(support_under(j, unders[j]), near);
            return support->second;
        };
        const auto        footing_below = [&](const size_t j, const Polygons &support, const bool with_model,
                                       const FlatBead *kept) {
            return footing_near(j, near, support,
                with_model && model_near(j, near) ? &model_under(j, unders[j]) : nullptr, kept, &stub);
        };
        const auto        needs = [&](const size_t j, const bool with_model, double &added) {
            const Polygons         *support = nullptr;
            std::optional<Polygons> without, with_stub;
            const auto with = [&]() -> const Polygons & {
                if (! with_stub)
                    with_stub = footing_below(j, *support, with_model, &stub);
                return *with_stub;
            };
            for (const FlatBead &bead : beads[j]) {
                if (! bead.box.overlap(stub.box) || bead.dropped)
                    continue;
                if (! bead.stub() && ! comes(bead))
                    continue;
                if (! without) {
                    support = &support_below(j);
                    // Set in any case: once the slicing is cancelled, no task starts, and none of this counts.
                    Polygons   &found = without.emplace();
                    const auto  find  = [&]() { found = footing_below(j, *support, with_model, nullptr); };
                    // Mostly the footing with the stub is asked for too: threads with no stub to judge find it now.
                    if (2 * judging.load(std::memory_order_relaxed) < tbb::this_task_arena::max_concurrency())
                        tbb::this_task_arena::isolate([&]() { tbb::parallel_invoke(find, with); });
                    else
                        find();
                }
                if (bead.stub() && ! bead.stands(*without) && bead.stands(with()))
                    return true;
                const double run = longest(bead, *without);
                // Held all over at the place of the stub, the bead does without it.
                if (run <= 0.)
                    continue;
                if (run > 1.5 * double(stub.width) && run > longest(bead, with()) + scaled<double>(.01))
                    return true;
                added += bead.over_nothing(stub.box, *without) - bead.over_nothing(stub.box, with());
                if (added > stub.hangs + scaled<double>(.001))
                    return true;
                // A bead is held as far as half its width beyond what lies below it, so one passing beside the
                // stub may lose its hold there while as much of it lies over nothing as with the stub. Asked for
                // last, as it takes the longest to find.
                if (const double length = hanging(bead, place, *without);
                    length > 0. && length > hanging(bead, place, with()) + scaled<double>(.001))
                    return true;
            }
            return false;
        };
        // The model below the layer above is asked for only where the support does not hold what lies on the stub, and
        // the model lies near the stub. A model farther away could hold only the far end of a run passing there, so the
        // stub stays without asking for it.
        const auto needed = [&](const bool with_model) {
            double added = 0.;
            return std::any_of(above[i].begin(), above[i].end(),
                [&](const size_t j) { return needs(j, with_model, added); });
        };
        const auto model_may_hold = [&]() {
            return std::any_of(above[i].begin(), above[i].end(),
                [&](const size_t j) { return model_near(j, near); });
        };
        return needed(false) && (plate_only || ! model_may_hold() || needed(true));
    };
    parallel_in_order(before, [&](const size_t k) {
        throw_if_canceled(object);
        const Judged &at = judged[k];
        judging.fetch_add(1, std::memory_order_relaxed);
        if (stays(at))
            at.stub->dropped = false;
        judging.fetch_sub(1, std::memory_order_relaxed);
        for (const size_t j : above[at.layer])
            done_with(unders[j]);
    });
    std::vector<size_t> dropped(layers.size(), 0);
    for (const Judged &at : judged)
        if (at.stub->dropped)
            ++ dropped[at.layer];
    for_support_layers(object, [&](const size_t i) {
        if (dropped[i] == 0)
            return;
        ExtrusionEntityCollection &fills = layers[i]->support_fills;
        remove_extrusions_if(fills, [&stubs = beads[i]](const ExtrusionEntity &entity) {
            return std::any_of(stubs.begin(), stubs.end(),
                [&entity](const FlatBead &bead) { return bead.dropped && bead.entity == &entity; });
        });
        covered[i] = support_material(fills, &object, false, &materials[i]);
    });
    return std::accumulate(dropped.begin(), dropped.end(), size_t(0));
}

// The dots of the base of each layer that hang, see hanging_dot() in remove_floating_support_crumbs(), once those of
// the layers below are gone too: whether each of its extrusions is one, in the order any_extrusion_of() takes them, or
// nothing where none is. A guess by the beads right below a dot, for the layers to be checked side by side as they
// will be without their dots. A dot near the model is taken to stand on it.
static std::vector<std::vector<char>> guess_hanging_dots(const PrintObject &object, const coord_t near_margin)
{
    const PrintObjectConfig           &config = object.config();
    const auto                         layers = object.support_layers();
    const double                       gap    = model_footing_gap(object);
    std::vector<std::vector<char>>     hanging(layers.size());
    std::vector<std::vector<FlatBead>> beads(layers.size());
    tbb::parallel_for(size_t(0), layers.size(), [&](const size_t i) {
        beads[i] = flat_beads(layers[i]->support_fills, config);
    });
    // Whether the axis of a dot comes over a bead grown by footing_reach().
    const auto over = [](const FlatBead &dot, const FlatBead &bead) {
        for (const PiecedBead &stretch : bead.near(dot.box))
            for (const BeadPiece &piece : stretch.pieces)
                for (const BeadPiece &part : dot.pieces)
                    for (size_t k = 0; k + 1 < piece.axis.size(); ++ k)
                        for (size_t l = 0; l + 1 < part.axis.size(); ++ l)
                            if (segments_within(piece.axis.points[k], piece.axis.points[k + 1], part.axis.points[l],
                                    part.axis.points[l + 1], .5 * double(piece.width) + double(footing_reach())))
                                return true;
        return false;
    };
    for (size_t i = 1; i < layers.size(); ++ i) {
        throw_if_canceled(object);
        const double bottom = layers[i]->bottom_z();
        if (bottom < EPSILON)
            continue;
        std::vector<FlatBead*> dots;
        for (FlatBead &bead : beads[i])
            if (bead.base && bead.dot() && std::none_of(bead.pieces.begin(), bead.pieces.end(),
                    [](const BeadPiece &piece) { return piece.axis.length() > double(piece.width); }))
                dots.push_back(&bead);
        tbb::parallel_for(size_t(0), dots.size(), [&](const size_t k) {
            FlatBead &dot = *dots[k];
            for (size_t j = i; j -- > 0 && layers[j]->print_z > bottom - EPSILON;)
                if (layers[j]->print_z < bottom + EPSILON &&
                    std::any_of(beads[j].begin(), beads[j].end(), [&dot, &over](const FlatBead &bead) {
                        return ! bead.dropped && bead.box.overlap(dot.box) && over(dot, bead); }))
                    return;
            dot.dropped = config.support_on_build_plate_only || ! model_slices_near(object,
                Polygons{ dot.box.polygon() }, bottom - gap - EPSILON, bottom + EPSILON, near_margin);
        });
        std::vector<const ExtrusionEntity*> gone;
        for (const FlatBead *dot : dots)
            if (dot->dropped)
                gone.push_back(dot->entity);
        if (gone.empty())
            continue;
        std::sort(gone.begin(), gone.end());
        any_extrusion_of(layers[i]->support_fills, [&gone, &at = hanging[i]](const ExtrusionEntity &entity) {
            at.push_back(char(std::binary_search(gone.begin(), gone.end(), &entity)));
            return false;
        });
    }
    return hanging;
}

// A line of a sparse roof running along its outline from one line of its pattern to the next hangs where the roof below
// ends farther in or prints no such run, and as it bends, it bridges nothing: it falls. What is printed of its axis
// instead: the runs hanging between two bearings no farther apart than span go straight from one to the other, where
// the bead of the straight way prints within the support, legal, and off the lines near it, others(box), by a quarter
// of a line at least, and else are left out, as they are on the other side of the pattern. Of a loop, the whole contact
// of a lone tip, none is left out, and it stays a loop at least as far across. A run reaching farther from the straight
// way than half of span stays: so near, the model over it is about as near to a line as in the middle between two, or
// somewhat farther from one where the run is left out. So does one ending in the air or between bearings farther apart.
// Empty where nothing changes.
template<typename Others>
static Polylines straight_roof_line(Polyline axis, const double width, const Polygons &reach, const double span,
    const Polygons &legal, const Others &others)
{
    const bool loop = axis.first_point().distance_to(axis.last_point()) <= width;
    if (loop) {
        // It starts where it is held.
        if (axis.is_closed())
            axis.points.pop_back();
        const auto held = std::find_if(axis.points.begin(), axis.points.end(),
            [&reach](const Point &point) { return contains(reach, point); });
        if (held == axis.points.end())
            return {};
        std::rotate(axis.points.begin(), held, axis.points.end());
        axis.points.push_back(axis.points.front());
    }
    std::vector<double> at{ 0. };
    for (size_t i = 1; i < axis.size(); ++ i)
        at.push_back(at.back() + axis.points[i].distance_to(axis.points[i - 1]));
    // How far along the axis a point of it lies.
    const auto along = [&axis, &at](const Point &point) {
        double nearest = std::numeric_limits<double>::max(), where = 0.;
        for (size_t i = 0; i + 1 < axis.size(); ++ i) {
            const double distance = Line(axis.points[i], axis.points[i + 1]).distance_to(point);
            if (distance < nearest) {
                nearest = distance;
                where   = std::min(at[i] + axis.points[i].distance_to(point), at[i + 1]);
            }
        }
        return where;
    };
    // The points of the axis from one place along it to another.
    const auto points = [&axis, &at](const double from, const double to) {
        Points out;
        for (size_t i = 0; i < axis.size(); ++ i)
            if (at[i] > from && at[i] < to)
                out.push_back(axis.points[i]);
        return out;
    };
    struct Run { double from, to; Point a, b; };
    std::vector<Run> runs;
    for (const Polyline &part : hanging_parts(axis, width, reach, span)) {
        Run run{ along(part.first_point()), along(part.last_point()), part.first_point(), part.last_point() };
        if (run.from > run.to) {
            std::swap(run.from, run.to);
            std::swap(run.a, run.b);
        }
        const Line way(run.a, run.b);
        // Not a run whose ends lie on the axis more than once either.
        if (! at_axis_end(part, axis) && way.length() <= std::min(span, part.length() - SCALED_EPSILON) &&
            std::all_of(part.points.begin(), part.points.end(),
                [&way, span](const Point &point) { return way.distance_to(point) <= .5 * span; }) &&
            std::abs(run.to - run.from - part.length()) <= scaled<double>(.01))
            runs.push_back(run);
    }
    const auto goes_straight = [&](const Run &run) {
        const Polyline    way(run.a, run.b);
        const BoundingBox around = get_extents(way).inflated(coord_t(1.5 * width));
        // The line itself lies along the outline, closer to it than half its width.
        const Polygons off = diff(diff(organic_bead(way, width), organic_outlines_into_box(legal, around)),
            organic_bead(axis, width));
        if (! offset(off, - float(scaled<double>(.005))).empty())
            return false;
        Polylines near = others(around);
        near.emplace_back(points(-1., run.from));
        near.back().points.push_back(run.a);
        near.emplace_back(points(run.to, at.back() + 1.));
        near.back().points.insert(near.back().points.begin(), run.b);
        // The lines it joins run to its ends: beside them it is as near to these as the angle between them brings it.
        const double joint = std::min(1.5 * width, way.length() / 3.);
        Polygons     ends;
        for (const Point &end : { run.a, run.b }) {
            ends.push_back(make_circle(joint, SCALED_EPSILON));
            ends.back().translate(end);
        }
        return intersection_pl(diff_pl(Polylines{ way }, ends), offset(near, float(joint / 1.2))).empty();
    };
    // Whether what stays of a loop runs beside the straight way all along it.
    const auto flat = [&](const Run &run) {
        const Line way(run.a, run.b);
        Points     rest = points(-1., run.from);
        append(rest, points(run.to, at.back() + 1.));
        return std::all_of(rest.begin(), rest.end(),
            [&way, width](const Point &point) { return way.distance_to(point) < 1.25 * width; });
    };
    if (loop)
        runs.erase(std::remove_if(runs.begin(), runs.end(), [&](const Run &run) {
            return run.a.distance_to(run.b) <= width || flat(run) || ! goes_straight(run);
        }), runs.end());
    if (runs.empty())
        return {};
    std::sort(runs.begin(), runs.end(),
        [](const Run &one, const Run &other) { return one.from < other.from; });
    Polylines lines(1);
    double    from = -1.;
    for (const Run &run : runs) {
        append(lines.back().points, points(from, run.from));
        lines.back().points.push_back(run.a);
        if (! loop && ! goes_straight(run))
            lines.emplace_back();
        lines.back().points.push_back(run.b);
        from = run.to;
    }
    append(lines.back().points, points(from, at.back() + 1.));
    // A piece shorter than a line would print as a dot.
    lines.erase(std::remove_if(lines.begin(), lines.end(),
        [width](const Polyline &line) { return line.length() < width; }), lines.end());
    return lines;
}

// The lines of the sparse roof of layer i, among its extrusions fills, that change, with what is printed instead of
// each, see straight_roof_line(). gap is what they bridge, see roof_span().
static std::vector<std::pair<ExtrusionPath*, Polylines>> straight_roof_lines(const PrintObject &object, const size_t i,
    ExtrusionEntityCollection &fills, LayerFooting &footing, const coord_t gap)
{
    const SupportLayer         &layer  = *object.support_layers()[i];
    const PrintObjectConfig    &config = object.config();
    std::vector<ExtrusionPath*> paths;
    AxesOutsideReach            outside;
    const std::function<void(ExtrusionEntityCollection &)> collect = [&](ExtrusionEntityCollection &collection) {
        for (ExtrusionEntity *entity : collection.entities)
            if (entity->is_collection())
                collect(*static_cast<ExtrusionEntityCollection*>(entity));
            else if (auto *path = dynamic_cast<ExtrusionPath*>(entity);
                path != nullptr && path->role() == erSupportMaterialInterface && flat_support(config, *path)) {
                paths.push_back(path);
                outside.add(path->as_polyline(), scale_(path->width));
            }
    };
    collect(fills);
    outside.clip([&footing](const coord_t width) -> const Polygons & { return footing.reach(false, width); });
    std::vector<std::pair<ExtrusionPath*, Polylines>> changed;
    const Polygons                                    legal = to_polygons(layer.support_islands);
    // The paths of the layer with their boxes, collected once one of them is to go straight.
    struct Other { const ExtrusionPath *path; Polyline axis; BoundingBox box; };
    std::vector<Other> all;
    for (ExtrusionPath *path : paths) {
        throw_if_canceled(object);
        const Polyline axis = path->as_polyline();
        if (! outside.near(axis))
            continue;
        const auto others = [&fills, &all, path](const BoundingBox &box) {
            if (all.empty())
                for_each_extrusion_path(fills, [&all](const ExtrusionPath &other) {
                    Polyline          line   = other.as_polyline();
                    const BoundingBox extent = get_extents(line);
                    all.push_back({ &other, std::move(line), extent });
                });
            Polylines near;
            for (const Other &other : all)
                if (other.path != path && other.box.overlap(box))
                    near.emplace_back(other.axis);
            return near;
        };
        const coord_t width = scale_(path->width);
        const double  span  = free_span(config, gap, double(width));
        if (hanging_parts(axis, double(width), footing.reach(false, width), span).empty())
            continue;
        // The model may hold it up as well: it is looked at only for a line that hangs without it.
        Polylines straight = straight_roof_line(axis, double(width),
            footing.reach(! config.support_on_build_plate_only.value, width), span, legal, others);
        if (! straight.empty())
            changed.emplace_back(path, std::move(straight));
    }
    return changed;
}

size_t remove_floating_support_crumbs(PrintObject &object, const double max_area, std::vector<coordf_t> *floating,
    bool *read_model)
{
    if (read_model != nullptr)
        *read_model = false;
    if (on_belt(object))
        return 0;
    // What is kept of the material of each layer until the passes are done with it. With a filled base next to none of
    // it is found again.
    std::vector<OrganicLayerMaterial> materials(object.support_layers().size());
    std::vector<Polygons> covered   = support_covered(object, hollow_organic(object.config()) ? &materials : nullptr);
    size_t                removed   = 0;
    const coord_t         base_span = organic_base_span(object);
    const double          untold    = untold_share(object);
    ModelFootprints       model;
    // Contoured paths leave the height of their layer and fuzzy walls the slices, by as much as their noise adds up to:
    // the slices near the support then do not bound them, nor the sacrificial layer printed over a counterbore, which
    // they leave open. Fuzzy skin painted on has regions of its own.
    bool unbound = false;
    for (size_t r = 0; r < object.num_printing_regions(); ++ r) {
        const PrintRegionConfig &region = object.printing_region(r).config();
        unbound |= region.zaa_enabled.value || region.counterbore_hole_bridging.value == chbFilled ||
            (region.fuzzy_skin.value != FuzzySkinType::None &&
             region.fuzzy_skin.value != FuzzySkinType::Disabled_fuzzy);
    }
    if (! unbound) {
        // A support bead stands on what lies within its width of it.
        model.watched     = &covered;
        model.near_margin = SupportParameters(object).support_material_flow.scaled_width();
    }
    // Whether is() takes any of the layers right below layer i, see support_below().
    const auto any_below = [&object](const size_t i, const auto &is) {
        const auto    &layers = object.support_layers();
        const coordf_t bottom = layers[i]->print_z - layers[i]->height;
        for (size_t j = i; j -- > 0 && layers[j]->print_z > bottom - EPSILON;)
            if (layers[j]->print_z < bottom + EPSILON && is(j))
                return true;
        return false;
    };
    // The layers whose material the passes changed, and whether any of them lies right below layer i.
    std::vector<bool> changed_layers(covered.size(), false);
    const auto        below_changed = [&](const size_t i) {
        return any_below(i, [&changed_layers](const size_t j) { return bool(changed_layers[j]); });
    };
    // Where the support stands on the build plate only, the layers the check of all the layers below finds with no
    // island on nothing, see floating_islands(), which then judges an island as rooted below does.
    std::vector<char> grounded(covered.size(), 0);
    // Of each layer, the islands standing on the support below that stands so in turn, down to the bed, see
    // unused_appendage(), and whether all of its islands do.
    std::vector<Polygons> rooted;
    std::vector<char>     rooted_whole;
    size_t rooted_layers = 0;
    // Whether the support right below layer i, see support_below(), is rooted all over.
    const auto below_whole = [&](const size_t i) {
        return ! any_below(i, [&rooted_whole](const size_t j) { return ! rooted_whole[j]; });
    };
    double contact_margin = 0.;
    for (const Layer *layer : object.layers())
        contact_margin = std::max(contact_margin, layer->height);
    if (hollow_organic(object.config()))
        removed += drop_hanging_stubs(object, covered, materials, model, base_span, contact_margin);
    // A larger floating base fragment may be a dead appendage that joins a bed-rooted
    // branch above. Prune it only if it carries no interface or model contact before
    // that join. Raising the area cutoff alone would also discard needed tips. The branch may also be a tongue, a part
    // of a rooted island: what stands on it is rooted only where it stands on the rest of the support too, another
    // tongue of the layer included, but for those cut before it: the last of the tongues holding a load together stays.
    const auto unused_appendage = [&](size_t first, const ExPolygon &island, const Polygons &cut_before) {
        if (!object.config().support_on_build_plate_only)
            return false;
        Polygons branch = to_polygons(island);
        for (size_t j = first; !branch.empty() && j < covered.size(); ++j) {
            const SupportLayer &layer = *object.support_layers()[j];
            bool interface = false;
            for_each_extrusion_path(layer.support_fills, [&](const ExtrusionPath &path) {
                if (path.role() == erSupportMaterialInterface &&
                    !intersection(organic_bead(path.as_polyline(), scale_(path.width)), branch).empty())
                    interface = true;
            });
            if (interface)
                return false;
            // With no top interface the base itself can be the requested contact.
            if (under_model(object, layer, branch, contact_margin))
                return false;
            if (j + 1 == covered.size())
                break;
            // Only the layers up to this one are needed to recognize a rooted join. Preserve
            // the unchanged prefix instead of rebuilding every layer after a cut.
            if (rooted.empty()) {
                rooted.resize(covered.size());
                rooted_whole.resize(covered.size());
            }
            for (; rooted_layers <= j; ++rooted_layers) {
                // A layer found with no island on nothing is rooted all over, as long as neither it nor the support
                // right below it has changed since and that support is rooted all over too: most layers are, and
                // checked island by island again, the layers a climb rebuilt took most of the time of the passes.
                if (grounded[rooted_layers] && ! changed_layers[rooted_layers] && ! below_changed(rooted_layers) &&
                    below_whole(rooted_layers)) {
                    rooted[rooted_layers]       = covered[rooted_layers];
                    rooted_whole[rooted_layers] = true;
                    continue;
                }
                const SupportLayer &next_layer = *object.support_layers()[rooted_layers];
                NearPolygons footing;
                footing.grow = footing_reach();
                footing.append(support_below(object, rooted, rooted_layers));
                rooted[rooted_layers].clear();
                rooted_whole[rooted_layers] = true;
                for (ExPolygon &part : union_ex(covered[rooted_layers]))
                    if (Polygons shape = to_polygons(std::move(part)); next_layer.bottom_z() < EPSILON || footing.touch(shape))
                        append(rooted[rooted_layers], std::move(shape));
                    else
                        rooted_whole[rooted_layers] = false;
            }
            Polygons next;
            NearPolygons reach;
            reach.append(offset(branch, float(scaled<double>(0.01))));
            std::optional<NearPolygons> rest;
            for (ExPolygon &part : union_ex(covered[j + 1])) {
                Polygons shape = to_polygons(std::move(part));
                if (! reach.touch(shape))
                    continue;
                // Mostly nothing stands on the branch, and what holds the layer is not needed.
                if (! rest) {
                    rest.emplace();
                    rest->grow = footing_reach();
                    Polygons gone = reach.polygons;
                    if (j == first && ! cut_before.empty())
                        append(gone, offset(cut_before, footing_reach()));
                    rest->append(diff(support_below(object, rooted, j + 1), gone));
                }
                if (! rest->touch(shape))
                    append(next, std::move(shape));
            }
            branch = std::move(next);
        }
        return true;
    };
    // Whether nothing stands on a part of layer i: no support of the layer above over it, and no model within the top Z
    // distance, which it may be the contact for. What lies over it by less than margin does not stand on it.
    const auto carries_nothing = [&](size_t i, const ExPolygon &part, const float margin = 0.f) {
        const Polygons shape = margin > 0.f ? offset(part, - margin) : to_polygons(part);
        if (i + 1 < covered.size() && ! intersection(shape,
                organic_outlines_into_box(covered[i + 1], get_extents(shape).inflated(SCALED_EPSILON))).empty())
            return false;
        return ! under_model(object, *object.support_layers()[i], shape, contact_margin);
    };
    // Whether an island of layer i standing on nothing goes whatever the support stands on: a crumb, or one with
    // nothing over it but for a tenth of a line along its edge, as the contact of a tip that found no way down beside a
    // wall of the model it does not reach. A raft holds the model across a gap of its own.
    const auto  in_raft = [&object](const size_t i) { return i < object.slicing_parameters().raft_layers(); };
    const float edge    = 0.1f * SupportParameters(object).support_material_flow.scaled_width();
    const auto  no_use  = [&](const size_t i, const ExPolygon &island) {
        return island.area() < max_area || (! in_raft(i) && carries_nothing(i, island, edge));
    };
    const auto &config = object.config();
    const bool trim_walls = hollow_organic(config) && ! support_role_has_no_flow(config, erSupportMaterial);
    // A dot of the base, a bead no longer than its widest path is wide, none of its paths longer than it is wide,
    // stands on what lies under its axis: a path longer than it is wide is no dot, nor is a bead going on from it in a
    // stub of a wider path, which taken as a whole would be no longer than that stub is wide. One whose axis lies over
    // nothing hangs, though its edge touches what is below and a bead beside it keeps it in a rooted island:
    // hanging_parts() leaves runs that short out. Arachne lays such dots where a solid part runs out, over the slit
    // between the loops of the layer below. An interface is a contact, kept as a tongue's load is. Where the support
    // may stand on the model, the model footing joins the support below once a dot is found standing on nothing
    // without it.
    const auto hanging_dot = [&config](const ExtrusionEntity &entity, LayerFooting &footing, bool &model_added,
                                 bool &with_model) {
        Polylines axes;
        double    length = 0.;
        double    width  = 0.;
        bool      flat   = true;
        bool      long_path = false;
        for_each_extrusion_path(entity, [&](const ExtrusionPath &path) {
            flat = flat && path.role() == erSupportMaterial && flat_support(config, path);
            const double path_length = path.length();
            const double path_width  = double(scale_(path.width));
            length += path_length;
            width     = std::max(width, path_width);
            long_path = long_path || path_length > path_width;
            axes.emplace_back(path.as_polyline());
        });
        if (! flat || axes.empty() || long_path || length > width)
            return false;
        // Only the footing near the axes, which gives a dot the answer the footing of the whole layer does.
        const auto stands = [&]() {
            // Point by point: get_extents() leaves out the box of a path along an axis, which has no area.
            BoundingBox box;
            for (const Polyline &axis : axes)
                for (const Point &point : axis.points)
                    box.merge(point);
            box.offset(SCALED_EPSILON);
            return ! intersection_pl(axes, organic_outlines_into_box(footing.near(with_model, box), box)).empty();
        };
        if (stands())
            return false;
        if (model_added)
            return true;
        model_added = with_model = true;
        return ! stands();
    };
    // The tongues of a layer: the runs of the beads of its base that hang over what holds them, judged as those in
    // hanging_runs() are, grown into their beads, those that cut() takes.
    const auto find_tongues = [&object, &config, base_span](const ExtrusionEntityCollection &fills,
                                  LayerFooting &footing, const bool with_model, const auto &cut) {
        const auto reach = [&](const coord_t width) -> const Polygons & { return footing.reach(with_model, width); };
        const auto base  = [&config](const ExtrusionPath &path) {
            return path.role() == erSupportMaterial && flat_support(config, path);
        };
        AxesOutsideReach outside;
        for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
            if (base(path))
                outside.add(path.as_polyline(), scale_(path.width));
        });
        outside.clip(reach);
        // The beads that may leave the reach.
        std::vector<PiecedBead> near;
        for_each_bead_pieces(fills, base, [&](const std::vector<BeadPiece> &pieces, const Polyline &axis) {
            if (PiecedBead bead{ pieces, axis, base_span }; outside.mark_held(bead.pieces))
                near.push_back(std::move(bead));
        });
        const std::vector<std::vector<BeadRun>> hanging = beads_hanging_runs(object, near, 0, footing, with_model);
        Polygons tongues;
        for (size_t k = 0; k < near.size(); ++ k) {
            // Closed on itself where the round caps of its ends touch, see varying_bead_hanging_runs(); one width wide,
            // where its ends lie a width apart at most, see hanging_parts().
            const Polyline     &axis = near[k].axis;
            std::optional<Line> seam;
            if (axis.first_point() != axis.last_point() && axis.first_point().distance_to(axis.last_point()) <=
                    0.5 * double(near[k].pieces.front().width + near[k].pieces.back().width))
                seam = Line(axis.last_point(), axis.first_point());
            for (const BeadRun &run : hanging[k])
                for (const ExPolygon &tongue : union_ex(run_bead(run, seam)))
                    if (cut(tongue))
                        append(tongues, to_polygons(tongue));
        }
        return tongues;
    };
    // The widths the tongues of a layer are most likely looked for by, see find_tongues(): that of the narrowest path
    // of its base, and the commonest other one of the beads one width wide.
    const auto tongue_widths = [&config](const ExtrusionEntityCollection &fills) {
        const auto base = [&config](const ExtrusionPath &path) {
            return path.role() == erSupportMaterial && flat_support(config, path);
        };
        coord_t                   narrowest = std::numeric_limits<coord_t>::max();
        std::map<coord_t, size_t> beads;
        for_each_bead_pieces(fills, base, [&](const std::vector<BeadPiece> &pieces, const Polyline &) {
            const auto [low, high] = std::minmax_element(pieces.begin(), pieces.end(),
                [](const BeadPiece &a, const BeadPiece &b) { return a.width < b.width; });
            narrowest = std::min(narrowest, low->width);
            if (low->width == high->width)
                ++ beads[low->width];
        });
        std::vector<coord_t> widths;
        if (narrowest != std::numeric_limits<coord_t>::max())
            widths.push_back(narrowest);
        beads.erase(narrowest);
        if (! beads.empty())
            widths.push_back(std::max_element(beads.begin(), beads.end(),
                [](const auto &a, const auto &b) { return a.second < b.second; })->first);
        return widths;
    };
    // The gap the lines of a roof bridge, and whether they lie farther apart than the base bridges: those running round
    // between two others, a piece of the outline each, are then to go straight where they hang.
    const coord_t roof_gap     = roof_span(config, base_span);
    const bool    sparse_roofs = trim_walls && roof_gap > base_span;
    const double  sliver       = organic_sliver_area(object);
    // The passes below leave most layers as they are: no crumb, no dot, no tongue, no line of a sparse roof to change.
    // Such a layer only adds its floating heights, which, as all that its first pass finds, depend on it, the layer
    // above and the layers it stands on alone. So all the layers are first checked so, in parallel: read only, sharing
    // the footprints of the model with the passes, and without unused_appendage(), which keeps a cache of the layers it
    // climbs: a layer that would call it goes to the passes, as does one the passes find otherwise, and one over a
    // layer they change. Checked layer by layer only, these checks took almost all of the time of the passes.
    // Often all that changes are dots, which hang one over another through the largest layers. So the dots that go are
    // guessed, and each layer is checked as the passes find it: first with its dots, over the layers below without
    // theirs, where the passes have to drop the dots guessed and nothing else, and then without them. Where they do
    // otherwise, or leave a layer below otherwise than without the dots guessed, the layer goes to the passes.
    struct WithoutDots {
        ExtrusionEntityCollection fills;
        Polygons                  covered;
    };
    std::vector<std::vector<char>>            dots(covered.size());
    std::vector<std::unique_ptr<WithoutDots>> without_dots(covered.size());
    if (hollow_organic(config)) {
        dots = guess_hanging_dots(object, SupportParameters(object).support_material_flow.scaled_width());
        for_support_layers(object, [&](const size_t i) {
            throw_if_canceled(object);
            if (dots[i].empty())
                return;
            without_dots[i].reset(new WithoutDots{ object.support_layers()[i]->support_fills, {} });
            size_t at = 0;
            remove_extrusions_if(without_dots[i]->fills, [&](const ExtrusionEntity &) { return bool(dots[i][at ++]); });
            without_dots[i]->covered = support_material(without_dots[i]->fills, &object, false, &materials[i]);
        });
    }
    // The layers the passes leave otherwise than they were checked, and whether any of them lies right below layer i.
    std::vector<bool> other_layers(covered.size(), false);
    const auto        below_other = [&](const size_t i) {
        return any_below(i, [&other_layers](const size_t j) { return bool(other_layers[j]); });
    };
    std::vector<std::optional<std::vector<coordf_t>>> settled(covered.size());
    for_support_layers(object, [&](const size_t i) {
        throw_if_canceled(object);
        SupportLayer                &layer = *object.support_layers()[i];
        // The layer and those right below it, where any of them has dots to drop.
        std::vector<Polygons>        near_covered;
        const std::vector<Polygons> *state = &covered;
        if (without_dots[i] || any_below(i, [&](const size_t j) { return without_dots[j] != nullptr; })) {
            near_covered.resize(covered.size());
            near_covered[i] = covered[i];
            any_below(i, [&](const size_t j) {
                near_covered[j] = without_dots[j] ? without_dots[j]->covered : covered[j];
                return false;
            });
            state = &near_covered;
        }
        ExtrusionEntityCollection &fills = without_dots[i] ? without_dots[i]->fills : layer.support_fills;
        LayerFooting               footing(object, *state, i, model, nullptr);
        GrazingIslands             grazing{ sliver };
        ExPolygons                 kept;
        // Whether the passes would drop none of the islands.
        const auto                 islands_stay = [&]() {
            kept = floating_islands(object, *state, i, model, nullptr, floating != nullptr ? &grazing : nullptr);
            return config.support_on_build_plate_only ? kept.empty() :
                std::none_of(kept.begin(), kept.end(), [&](const ExPolygon &island) { return no_use(i, island); });
        };
        const bool                 stay = islands_stay();
        grounded[i] = config.support_on_build_plate_only && kept.empty();
        if (! stay)
            return;
        if (hollow_organic(config) && layer.bottom_z() >= EPSILON) {
            bool   model_added = config.support_on_build_plate_only;
            bool   with_model  = false;
            size_t at          = 0;
            if (any_extrusion_of(layer.support_fills, [&](const ExtrusionEntity &entity) {
                    const bool guessed = without_dots[i] && dots[i][at ++];
                    return hanging_dot(entity, footing, model_added, with_model) != guessed; }))
                return;
        }
        if (without_dots[i]) {
            near_covered[i] = without_dots[i]->covered;
            if (! islands_stay())
                return;
        }
        if (trim_walls && layer.bottom_z() >= EPSILON &&
            ! find_tongues(fills, footing, false, [&](const ExPolygon &tongue) {
                  return config.support_on_build_plate_only || carries_nothing(i, tongue); }).empty())
            return;
        if (sparse_roofs && layer.bottom_z() >= EPSILON && ! in_raft(i) &&
            ! straight_roof_lines(object, i, fills, footing, roof_gap).empty())
            return;
        std::vector<coordf_t> heights;
        if (floating != nullptr)
            append_floating_heights(heights, object, i, fills, std::move(kept), grazing.islands, footing, base_span,
                untold);
        settled[i] = std::move(heights);
    });
    // What the passes leave of a layer that its floating heights are found by. The passes of the layers above change
    // neither it nor what it stands on, so the heights of several layers are found at a time, in parallel: until then
    // each keeps the footing of its layer.
    struct Cleaned {
        size_t         layer;
        LayerFooting   footing;
        // The islands of the last pass, which drops none of them: those left on nothing for what they hold.
        ExPolygons     kept;
        GrazingIslands grazing;
    };
    std::vector<std::unique_ptr<Cleaned>> cleaned_layers;
    const auto                            find_heights = [&]() {
        tbb::parallel_for(size_t(0), cleaned_layers.size(), [&](const size_t k) {
            Cleaned              &at = *cleaned_layers[k];
            std::vector<coordf_t> found;
            append_floating_heights(found, object, at.layer, object.support_layers()[at.layer]->support_fills,
                std::move(at.kept), at.grazing.islands, at.footing, base_span, untold);
            settled[at.layer] = std::move(found);
        }, tbb::simple_partitioner());
        cleaned_layers.clear();
    };
    for (size_t i = 0; i < covered.size(); ++ i) {
        throw_if_canceled(object);
        const SupportLayer &layer = *object.support_layers()[i];
        ExtrusionEntityCollection &fills = object.support_layers()[i]->support_fills;
        // Not needed after this layer. Until here it is kept for a layer settled too: found from the start, the
        // material without the dots guessed could be a nanometre off the one it is compared with below.
        OrganicLayerMaterial       last  = std::move(materials[i]);
        if (settled[i] && ! below_other(i)) {
            // The pass of dots drops the collections it leaves empty, those already empty too.
            size_t at = 0;
            if (hollow_organic(config) && layer.bottom_z() >= EPSILON)
                removed += remove_extrusions_if(fills,
                    [&](const ExtrusionEntity &) { return without_dots[i] && dots[i][at ++]; });
            if (without_dots[i]) {
                covered[i]        = std::move(without_dots[i]->covered);
                changed_layers[i] = true;
                rooted_layers     = std::min(rooted_layers, i);
                without_dots[i].reset();
            }
            continue;
        }
        // The passes below change this layer only, not what it stands on.
        std::unique_ptr<Cleaned> cleaned(
            new Cleaned{ i, LayerFooting(object, covered, i, model, nullptr), {}, { sliver, {} } });
        LayerFooting   &footing = cleaned->footing;
        ExPolygons     &kept    = cleaned->kept;
        GrazingIslands &grazing = cleaned->grazing;
        const auto      material = [&]() {
            return support_material(fills, &object, layer.id() == 0 && std::abs(layer.bottom_z()) < EPSILON, &last);
        };
        bool            changed;
        // Whether the pass looks for dots and tongues: a dot or a tongue is one for its own axes and what lies below,
        // which a pass dropping whole extrusions leaves as they are, so after a pass that finds no tongue the next one
        // finds no dot and no tongue either, unless it drops crumbs: the tongues are looked for near the axes that
        // leave the reach of the narrowest of them, which a crumb may take away, and the reach of a wider bead, its
        // outline thinned by a wider offset, may leave an axis another one held. A pass that finds tongues may cut
        // paths short, making new dots, or leave a tongue it cannot cut off, which it may once other extrusions of the
        // layer go; and where the support stands on the build plate only, unused_appendage() judges a tongue by what
        // the layer holds, which any pass changes. A line of a sparse roof hangs by what lies below as well, and what
        // is printed instead of it does not.
        bool cuts = true;
        do {
            throw_if_canceled(object);
            changed = false;
            kept.clear();
            Polygons   crumbs;
            ExPolygons islands;
            // A pass that looks for tongues or dots needs the footing.
            tbb::parallel_invoke([&]() { islands = floating_islands(object, covered, i, model, nullptr,
                                             floating != nullptr ? &grazing : nullptr); },
                [&]() {
                    if (cuts && trim_walls && layer.bottom_z() >= EPSILON)
                        footing.near_polygons(false);
                });
            for (ExPolygon &island : islands)
                if (no_use(i, island) || unused_appendage(i, island, {})) {
                    append(crumbs, to_polygons(std::move(island)));
                    ++removed;
                } else
                    kept.emplace_back(std::move(island));
            // A whole island contains complete extrusions; partial tongues are clipped below. A sliver the union of the
            // beads leaves apart from them lies in none of them: dropping nothing, it would repeat the pass for ever.
            if (!crumbs.empty() && remove_extrusions_in(fills, crumbs)) {
                changed = true;
                covered[i] = material();
                changed_layers[i] = true;
                cuts              = true;
            }
            const bool look = cuts;
            cuts            = config.support_on_build_plate_only;
            // What the layer prints once its dots and the lines of its sparse roofs are done with.
            std::optional<Polygons> left;
            if (look && hollow_organic(config) && layer.bottom_z() >= EPSILON) {
                bool         model_added = config.support_on_build_plate_only;
                bool         with_model  = false;
                const size_t dots        = remove_extrusions_if(fills, [&](const ExtrusionEntity &entity) {
                    return hanging_dot(entity, footing, model_added, with_model);
                });
                if (dots != 0) {
                    removed += dots;
                    changed = true;
                }
            }
            if (look && sparse_roofs && layer.bottom_z() >= EPSILON && ! in_raft(i))
                for (auto &[path, lines] : straight_roof_lines(object, i, fills, footing, roof_gap)) {
                    path->polyline = Polyline3(std::move(lines.front()));
                    for (size_t k = 1; k < lines.size(); ++ k)
                        fills.append(ExtrusionPath(Polyline3(std::move(lines[k])), *path));
                    changed = true;
                }
            if (look && trim_walls && layer.bottom_z() >= EPSILON) {
                Polygons   unused;
                const auto cut = [&](const ExPolygon &tongue) {
                    if (! config.support_on_build_plate_only)
                        return carries_nothing(i, tongue);
                    if (! unused_appendage(i, tongue, unused))
                        return false;
                    append(unused, to_polygons(tongue));
                    return true;
                };
                bool     with_model = false;
                Polygons tongues;
                // Mostly a layer changed so far has no tongue, and what is left of it is its material. The reaches of
                // the footing are grown for the beads left: a dot may have been the narrowest.
                tbb::parallel_invoke(
                    [&]() {
                        footing.find_reaches(false, tongue_widths(fills));
                        tongues = find_tongues(fills, footing, with_model, cut);
                    },
                    [&]() {
                        if (changed)
                            left = material();
                    });
                // Where the support may stand on the model, a tongue over it stands on it: the model footing joins the support
                // below once a tongue is found without it.
                if (! tongues.empty() && ! config.support_on_build_plate_only) {
                    with_model = true;
                    tongues    = find_tongues(fills, footing, with_model, cut);
                }
                if (!tongues.empty()) {
                    left.reset();
                    cuts                  = true;
                    const Polygons region = union_(tongues);
                    // What stands on nothing once the tongues are cut off holds nothing above it: the islands of the
                    // layer so, found when a join first asks what holds the layer above.
                    const auto adrift = [&]() {
                        Polygons whole = std::move(covered[i]);
                        covered[i]     = diff(whole, region);
                        Polygons islands = to_polygons(floating_islands(object, covered, i, model));
                        covered[i]     = std::move(whole);
                        return islands;
                    };
                    const bool           top = i + 1 == covered.size();
                    // A route round runs along the edge of what holds it, where a bead of the layer may lie, and a
                    // join may hold the layer above.
                    const WallNeighbours neighbours(config, fills, region,
                        top ? nullptr : &object.support_layers()[i + 1]->support_fills,
                        top ? nullptr : &covered[i + 1], adrift);
                    Polygons legal = to_polygons(layer.support_islands);
                    Polygons interfaces;
                    if (!layer.support_islands.empty())
                        for_each_extrusion_path(fills, [&](const ExtrusionPath &path) {
                            if (path.role() == erSupportMaterialInterface)
                                append(interfaces, organic_bead(path.as_polyline(), scale_(path.width)));
                        });
                    if (!interfaces.empty())
                        legal = diff(legal, union_(interfaces));
                    // Its joins and routes round may stand on the model farther from the support than model_footing()
                    // looks for it near, see ModelFootprints::near_model.
                    if (with_model)
                        model.near_model.store(true, std::memory_order_relaxed);
                    BaseClips clips(region, footing.polygons(with_model),
                        layer.support_islands.empty() ? nullptr : &legal);
                    clips.prepare(fills);
                    const size_t trimmed = trim_unsupported_base(fills, clips, neighbours, config, base_span);
                    removed += trimmed;
                    changed = changed || trimmed != 0;
                }
            }
            if (changed) {
                covered[i] = left ? std::move(*left) : material();
                changed_layers[i] = true;
                rooted_layers = std::min(rooted_layers, i);
            }
            // Clipping a tongue can disconnect tiny fill paths on the same layer.
        } while (changed);
        other_layers[i] = without_dots[i] ? covered[i] != without_dots[i]->covered : changed_layers[i];
        without_dots[i].reset();
        if (floating != nullptr) {
            cleaned_layers.emplace_back(std::move(cleaned));
            if (cleaned_layers.size() == 16)
                find_heights();
        }
    }
    find_heights();
    throw_if_canceled(object);
    if (floating != nullptr)
        for (std::optional<std::vector<coordf_t>> &found : settled)
            // A layer has none where a loop in parallel around all this is stopped, which stops the loops here too.
            if (found)
                append(*floating, std::move(*found));
    // The paths of the model are read only into the footprints, see model_material().
    if (read_model != nullptr)
        *read_model = unbound ? ! model.layers.empty() : model.near_model.load();
    return removed;
}

Polygons organic_solid_fill(const ExPolygon &island, const Polygons &solid, const coord_t width, bool &walled)
{
    // A layer may have many islands and solid parts. Most of the parts lie in other islands, and one part may reach
    // over many of them.
    const Polygons island_polygons = to_polygons(island);
    const Polygons island_solid    = intersection(island_polygons,
        organic_outlines_into_box(solid, get_extents(island.contour).inflated(SCALED_EPSILON)));
    walled = island_solid.empty() || 2. * area(island_solid) <= island.area();
    if (island_solid.empty())
        return {};
    return walled ? intersection(island_solid, offset(island_polygons, - 2.f * float(width))) : island_polygons;
}

Polygons organic_solid_material(const ExPolygon &island, const Polygons &solid, const coord_t width, bool &walled,
    Polygons *slivers, Polygons *parts)
{
    Polygons part = organic_solid_fill(island, solid, width, walled);
    if (! walled || part.empty())
        return part;
    // A sliver of a solid part narrower than a line, which a spiral of loops a line wide does not fill, is left out:
    // the paths print it only on what holds it up, see organic_split_solid_islands().
    Polygons material = opening(part, 0.5f * float(width));
    if (slivers != nullptr || parts != nullptr)
        if (Polygons out = diff(part, material); ! out.empty()) {
            if (slivers != nullptr)
                append(*slivers, std::move(out));
            if (parts != nullptr)
                append(*parts, std::move(part));
        }
    return material;
}

Polygons organic_solid_slivers(const Polygons &bodies, const Polygons &solid, const coord_t width)
{
    Polygons slivers;
    if (! solid.empty())
        for (const ExPolygon &body : union_ex(bodies)) {
            bool walled = true;
            organic_solid_material(body, solid, width, walled, &slivers);
        }
    return slivers;
}

namespace {

// What of the solid parts of a hollow Organic layer nothing holds up: the slivers the trees inside its bodies take for
// no material, see SupportGeneratorLayer::solid_slivers, but where a tree of the layer reaches them. Both are looked up
// by their boxes, as a large layer has thousands of each.
class UnheldSolid
{
public:
    // None on the print bed, which holds up all of a solid part. Where the trees grew none, the slivers of the bodies.
    UnheldSolid(const SupportGeneratorLayer *layer, const coord_t width)
    {
        if (layer == nullptr || layer->bottom_z < EPSILON || layer->solid_polygons.empty())
            return;
        if (layer->solid_slivers)
            m_slivers = &*layer->solid_slivers;
        else {
            m_found   = organic_solid_slivers(layer->polygons, layer->solid_polygons, width);
            m_slivers = &m_found;
        }
        if (m_slivers->empty())
            return;
        m_trees = &layer->inner_trees;
        index(*m_slivers, m_sliver_index);
        index(*m_trees, m_tree_index);
    }
    UnheldSolid(const UnheldSolid &)            = delete;
    UnheldSolid &operator=(const UnheldSolid &) = delete;

    bool empty() const { return m_slivers == nullptr || m_slivers->empty(); }

    // A part without the trees of the layer: a tree takes slivers for no material and may grow over them, but its loops
    // print there, which keep off what the layer prints otherwise and find no room left beside a bead across a tree two
    // lines wide, see organic_generate_inner_tree_paths(). Of a solid part, only slivers lie under a tree.
    Polygons without_trees(const Polygons &part) const
    {
        if (this->empty() || part.empty() || m_trees->empty())
            return part;
        const Polygons trees = near(*m_trees, m_tree_index, get_extents(part));
        return trees.empty() ? part : diff(part, trees);
    }

    // What of a part lies in the slivers.
    Polygons in_slivers(const Polygons &part) const
    {
        if (this->empty() || part.empty())
            return {};
        const Polygons slivers = near(*m_slivers, m_sliver_index, get_extents(part));
        return slivers.empty() ? Polygons() : intersection(part, slivers);
    }

    // The pieces of a solid part, whole, but those lying all in the slivers, which no tree reaches.
    Polygons held(const Polygons &part) const
    {
        if (this->empty() || part.empty())
            return part;
        const BoundingBox box     = get_extents(part);
        const Polygons    slivers = near(*m_slivers, m_sliver_index, box);
        if (slivers.empty())
            return part;
        // What of the part lies out of the slivers holds its piece up: the rest of a solid part the trees take for
        // material, or what of one an outline grown after them opens. But not the hairs, nanometres across, Clipper
        // leaves along the slivers where it rounds the points edges cross at.
        ExPolygons holding;
        for (ExPolygon &out : diff_ex(part, slivers))
            if (wider_than_rounding(out))
                holding.emplace_back(std::move(out));
        ExPolygons pieces = union_ex(part);
        if (pieces.size() == 1 && ! holding.empty())
            return part;
        std::vector<bool>   kept(pieces.size(), false);
        std::vector<size_t> all(pieces.size());
        for (size_t i = 0; i < pieces.size(); ++ i)
            all[i] = i;
        mark(pieces, all, holding, kept);
        // A tree reaching a piece of slivers alone holds it up too. The trees are looked for near each piece left, as
        // those between pieces far apart reach none of them. The pieces near the same trees are cut against them at
        // once, each tree once, and those near none in common apart: a cut sweeps all it is given together.
        std::vector<size_t>                left;
        std::vector<size_t>                group;
        std::vector<size_t>                near_left;
        std::unordered_map<size_t, size_t> first_near;
        const auto                         root = [&group](size_t j) {
            while (group[j] != j)
                j = group[j] = group[group[j]];
            return j;
        };
        for (size_t i = 0; i < pieces.size(); ++ i)
            if (! kept[i]) {
                const size_t j = left.size();
                left.push_back(i);
                group.push_back(j);
                visit_near(m_tree_index, get_extents(pieces[i].contour), [&](const size_t k) {
                    if (const auto [found, added] = first_near.try_emplace(k, j); added)
                        near_left.push_back(k);
                    else
                        group[root(j)] = root(found->second);
                });
            }
        if (! near_left.empty()) {
            // What a group's trees reach lies in its own pieces, among which alone it is looked for.
            std::vector<Polygons>            trees(left.size()), alone(left.size());
            std::vector<std::vector<size_t>> members(left.size());
            for (const size_t k : near_left)
                trees[root(first_near[k])].push_back((*m_trees)[k]);
            for (size_t j = 0; j < left.size(); ++ j)
                if (const size_t r = root(j); ! trees[r].empty()) {
                    append(alone[r], to_polygons(pieces[left[j]]));
                    members[r].push_back(left[j]);
                }
            for (size_t j = 0; j < left.size(); ++ j)
                if (! trees[j].empty())
                    mark(pieces, members[j], intersection_ex(alone[j], trees[j]), kept);
        }
        Polygons out;
        for (size_t i = 0; i < pieces.size(); ++ i)
            if (kept[i])
                append(out, to_polygons(std::move(pieces[i])));
        return out;
    }

private:
    using Tree = AABBTreeIndirect::Tree<2, coord_t>;

    // Twice the area by the perimeter is the width of a strip.
    static bool wider_than_rounding(const ExPolygon &out)
    {
        double perimeter = out.contour.length();
        for (const Polygon &hole : out.holes)
            perimeter += hole.length();
        return 2. * out.area() > double(SCALED_EPSILON) * perimeter;
    }
    static void index(const Polygons &polygons, Tree &tree)
    {
        std::vector<AABBTreeIndirect::BoundingBoxWrapper> boxes;
        boxes.reserve(polygons.size());
        for (size_t i = 0; i < polygons.size(); ++ i)
            boxes.emplace_back(i, get_extents(polygons[i]));
        tree.build_modify_input(boxes);
    }
    template<typename Visit> static void visit_near(const Tree &tree, const BoundingBox &box, Visit &&visit)
    {
        AABBTreeIndirect::traverse(tree, AABBTreeIndirect::intersecting(Tree::BoundingBox(box.min, box.max)),
            [&visit](const Tree::Node &node) {
                visit(node.idx);
                return true;
            });
    }
    // The polygons near the box, cut to it, as one of them may reach far beyond it.
    static Polygons near(const Polygons &polygons, const Tree &tree, const BoundingBox &box)
    {
        Polygons out;
        visit_near(tree, box, [&polygons, &out](const size_t i) { out.push_back(polygons[i]); });
        return ClipperUtils::clip_clipper_polygons_with_subject_bbox(out, box.inflated(SCALED_EPSILON));
    }
    // Marks the pieces anything of holding lies in, of the candidates, among which lies all of it. Each part of
    // holding lies in one piece, and its box in the box of the piece, but for what Clipper rounds: that piece is the
    // only one whose box holds it but where pieces nest in rings of others, and only then are those tried, each once
    // with all the parts its box holds. A piece with narrow pieces around it, in the gaps of a comb, is looked for in
    // no more than its own, and a narrow piece with many around it, a lattice, is tried once.
    static void mark(const ExPolygons &pieces, const std::vector<size_t> &candidates, const ExPolygons &holding,
        std::vector<bool> &kept)
    {
        if (holding.empty())
            return;
        std::vector<BoundingBox>                          boxes;
        std::vector<AABBTreeIndirect::BoundingBoxWrapper> wrapped;
        boxes.reserve(candidates.size());
        wrapped.reserve(candidates.size());
        for (size_t c = 0; c < candidates.size(); ++ c) {
            boxes.emplace_back(get_extents(pieces[candidates[c]].contour).inflated(SCALED_EPSILON));
            wrapped.emplace_back(c, boxes.back());
        }
        Tree tree;
        tree.build_modify_input(wrapped);
        std::vector<Polygons> tried(candidates.size());
        for (const ExPolygon &part : holding) {
            const BoundingBox   box = get_extents(part.contour);
            std::vector<size_t> around;
            visit_near(tree, box, [&boxes, &box, &around](const size_t c) {
                if (boxes[c].contains(box))
                    around.push_back(c);
            });
            if (around.size() == 1)
                kept[candidates[around.front()]] = true;
            else
                for (const size_t c : around)
                    append(tried[c], to_polygons(part));
        }
        for (size_t c = 0; c < candidates.size(); ++ c)
            if (const size_t i = candidates[c];
                ! kept[i] && ! tried[c].empty() && ! intersection(to_polygons(pieces[i]), tried[c]).empty())
                kept[i] = true;
    }

    Polygons        m_found;
    const Polygons *m_slivers = nullptr;
    const Polygons *m_trees   = nullptr;
    Tree            m_sliver_index;
    Tree            m_tree_index;
};

// Organic: the solid parts of a hollow body, the bodies widened under an interface, see organic_solid_fill(), and the
// islands to be printed as walls. The trees inside the bodies grow under no more of a solid part than they take for
// material, see organic_solid_material(): a sliver narrower than a line, printed as Arachne lays it or where it lays
// only dots as a bead a line wide along its middle, see organic_extrude_solid_fill(), hangs unless the rest of its
// piece or a tree under it holds it. So of an island printed with a wall, a body or a part of one an interface of its
// layer leaves, its walls cutting into the solid part along the interface too, a piece of the solid part is printed
// whole, but not one lying all in the slivers, which no tree reaches, and nothing of it over a tree of the layer. The
// trees of the layer below carry what of the slivers is printed, see organic_printed_slivers(). A piece the trees did
// not see, where the outline grew after them, is printed as it is.
// The walls go to walls and what is printed solid to fill, for one island.
void split_solid_island(const ExPolygon &island, const NearPolygons &solid, const coord_t width, Polygons &walls,
    Polygons &fill, const UnheldSolid &unheld)
{
    bool     walled = true;
    // With the rule the inner trees use, see organic_grow_trees_inside_hollow_bodies().
    Polygons part   = organic_solid_fill(island,
        solid.around({ get_extents(island.contour).inflated(SCALED_EPSILON) }), width, walled);
    if (walled) {
        if (! unheld.empty())
            part = unheld.without_trees(unheld.held(part));
        append(walls, to_polygons(island));
    }
    append(fill, std::move(part));
}

// Prints parts side by side, print(i, paths) the paths of part i, and appends them to dst in the order of the parts. A
// layer under a wide roof has hundreds of them.
template<typename Print> void extrude_side_by_side(ExtrusionEntitiesPtr &dst, const size_t parts, const Print &print)
{
    std::vector<ExtrusionEntityCollection> printed(parts);
    parallel_for_first_error(parts, 1, [&](const size_t i) { print(i, printed[i].entities); });
    for (ExtrusionEntityCollection &part : printed) {
        dst.insert(dst.end(), part.entities.begin(), part.entities.end());
        part.entities.clear();
    }
}

} // namespace

Polygons organic_split_solid_islands(const Polygons &polygons, const Polygons &solid, const coord_t width,
    Polygons &fill, const SupportGeneratorLayer *layer)
{
    if (solid.empty())
        return polygons;
    const UnheldSolid unheld(layer, width);
    NearPolygons      solid_near;
    solid_near.append(solid);
    Polygons walls;
    for (const ExPolygon &island : union_ex(polygons))
        split_solid_island(island, solid_near, width, walls, fill, unheld);
    return walls;
}

Polygons organic_printed_slivers(const Polygons &parts, const SupportGeneratorLayer &layer, const coord_t width)
{
    // The solid parts of all the islands at once: each piece of one lies in its island, apart from the others.
    const UnheldSolid unheld(&layer, width);
    return unheld.in_slivers(unheld.without_trees(unheld.held(parts)));
}

Polygons organic_extrude_solid_islands(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Polygons &solid, const Flow &flow,
    const PrintConfig &print_config, const PrintObjectConfig &object_config, const SupportGeneratorLayer *layer)
{
    if (solid.empty())
        return polygons;
    const UnheldSolid unheld(layer, flow.scaled_width());
    NearPolygons      solid_near;
    solid_near.append(solid);
    // Island by island, as the paths are to follow one another.
    const ExPolygons      islands = union_ex(polygons);
    std::vector<Polygons> walls(islands.size());
    extrude_side_by_side(dst, islands.size(), [&](const size_t i, ExtrusionEntitiesPtr &paths) {
        Polygons fill;
        for (const ExPolygon &island : union_ex(to_polygons(islands[i])))
            split_solid_island(island, solid_near, flow.scaled_width(), walls[i], fill, unheld);
        organic_extrude_solid_fill(paths, fill, flow, print_config, object_config);
    });
    Polygons all_walls;
    for (Polygons &island_walls : walls)
        append(all_walls, std::move(island_walls));
    return all_walls;
}

// Organic: print solid parts of a hollow body as spirals. The spiral is Arachne's, its loops as wide as the part leaves
// room for: loops of a fixed width leave a slit up to a line wide where they run out, along the middle
// of a part mostly, and as the part widens going up, the loop the layer above starts there lies over the slit.
void organic_extrude_solid_fill(ExtrusionEntitiesPtr &dst, const Polygons &fill, const Flow &flow, const PrintConfig &print_config,
    const PrintObjectConfig &object_config)
{
    if (fill.empty())
        return;
    FillParams params;
    params.density        = 1.f;
    params.dont_adjust    = false;
    params.use_arachne    = true;
    params.layer_height   = flow.height();
    params.extrusion_role = ExtrusionRole::erSupportMaterial;
    // The fill sets its outermost loop half a line inside the outline, as a wall.
    ExPolygons regions = union_ex(fill);
    extrude_side_by_side(dst, regions.size(), [&](const size_t i, ExtrusionEntitiesPtr &paths) {
        std::unique_ptr<Fill> filler(Fill::new_from_type(ipSpiralInset));
        filler->spacing             = flow.spacing();
        filler->print_config        = &print_config;
        filler->print_object_config = &object_config;
        filler->set_bounding_box(get_extents(regions[i]));
        const Surface  surface(stInternal, std::move(regions[i]));
        ThickPolylines loops;
        try {
            loops = filler->fill_surface_arachne(&surface, params);
        } catch (InfillFailedException &) {
        }
        // A piece shorter than a quarter of a line, as Arachne fits in the middle of a part apart from the spiral, is a
        // dot printed after a travel of its own.
        loops.erase(std::remove_if(loops.begin(), loops.end(),
            [&flow](const ThickPolyline &loop) { return loop.length() < 0.25 * double(flow.scaled_width()); }), loops.end());
        // Arachne at times lays nothing but such dots in a part a couple of lines across. Left out, the part would hold
        // nothing up where the trees take it for material, see organic_grow_trees_inside_hollow_bodies(): it is filled
        // with loops going inward, or where it is too narrow for one, with a bead along its middle as wide as it is and
        // a line at least.
        if (loops.empty()) {
            if (Polylines inward = organic_inward_loops(to_polygons(surface.expolygon), flow); ! inward.empty()) {
                extrusion_entities_append_paths(paths, std::move(inward), ExtrusionRole::erSupportMaterial,
                    flow.mm3_per_mm(), flow.width(), flow.height());
                return;
            }
            const float half = 0.5f * float(flow.scaled_width());
            Geometry::MedialAxis(half, 2. * flow.scaled_width(), surface.expolygon).build(&loops);
            for (ThickPolyline &middle : loops)
                for (coordf_t &bead : middle.width)
                    bead = std::max(bead, coordf_t(flow.scaled_width()));
        }
        for (const ThickPolyline &loop : loops) {
            // A path for each width along a piece, kept together so that they print in a row: apart, a short one
            // could be left alone between travels where dots are removed around it.
            ExtrusionMultiPath piece = thick_polyline_to_multi_path(loop, ExtrusionRole::erSupportMaterial, flow,
                scaled<float>(0.05), float(SCALED_EPSILON));
            if (piece.paths.empty())
                continue;
            if (piece.first_point() == piece.last_point())
                paths.emplace_back(new ExtrusionLoop(std::move(piece.paths)));
            else
                paths.emplace_back(new ExtrusionMultiPath(std::move(piece)));
        }
    });
}

} // namespace Slic3r
