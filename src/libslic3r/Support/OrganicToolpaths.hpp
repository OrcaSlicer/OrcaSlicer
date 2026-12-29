#pragma once

// The toolpath helpers of Organic tree supports: the axes of their interfaces, their walls, the solid parts of their
// bodies, and the parts of them standing on nothing.

#include "SupportLayer.hpp"
#include "SupportParameters.hpp"
#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../ExtrusionEntity.hpp"
#include "../ExtrusionEntityCollection.hpp"
#include "../Polygon.hpp"
#include "../Point.hpp"
#include "../Polyline.hpp"
#include "../PrintBase.hpp"
#include "../libslic3r.h"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class Fill;
class Flow;
class Layer;
class Print;
class PrintObject;
class SupportLayer;
class ToolOrdering;
struct PrintInstance;

// Reserve dense feet only in a sparse first-layer flange; fill a solid flange as one region. A foot is reserved where
// what the first layer prints, island by island, would leave what it holds over nothing: a lone foot, which starts no
// tree, in part, the foot of a tree whole. Every foot is reserved where the lines of the flange lie too far apart to
// hold a bead midway between them, and so is the foot of a tree found on no island, and of every tree after a few
// starts of the check. beside holds the paths the layer prints beside the flange, which hold what lies over them as its
// lines do.
void organic_fill_first_layer(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Polygons &feet, const Polygons &lone_feet,
    Fill *filler, float density, ExtrusionRole role, const Flow &flow, const SupportParameters &support_params,
    const PrintObject &object, const ExtrusionEntitiesPtr &beside = {});

// Print inner tree loops beside the material already printed on their layer, splicing loops touching a base wall into
// it, and a bead along the middle of each gap the loops leave open half a line wide or more. The walls are the support
// paths of dst, or those given where dst holds fill lines too, as a raft layer does.
void organic_generate_inner_tree_paths(ExtrusionEntitiesPtr &dst, const Polygons &trees, const Polygons &printed, const Flow &flow,
    const ExtrusionEntitiesPtr *walls = nullptr);

// Supply local interface paths beneath unheld base paths, carrying their load down through consecutive interface
// layers. Uses actual extrusions so sparse interface polygons alone cannot terminate a tree in a gap, and a wall of a
// body over a roof receding going up does not stand between its lines. Take copies of the bottom interfaces, the top
// interfaces and the top contacts before toolpath ownership merges move or clear the original interface polygons.
std::vector<SupportGeneratorLayer> organic_interface_layers(const SupportGeneratorLayersPtr &interfaces,
    const SupportGeneratorLayersPtr &top_contacts);
// On a belt the floor slopes, and an anchor may rest on it at any height.
void organic_anchor_interfaces(const std::vector<SupportLayer*> &layers,
    const std::vector<SupportGeneratorLayer> &interfaces, const SupportParameters &support_params, bool on_belt = false);

// Contact obligations use the original overhang, independently of fill expansion.
Polylines organic_contact_axes(const ExPolygon &region, coord_t width);

// Complete narrow oriented regions of a dense Organic interface with legal
// fixed-width axes not already covered by material, the union of the beads of the chosen pattern.
Polylines organic_interface_gap_paths(const ExPolygon &region, const Polygons &material, coord_t width);

// The area a bead of the scaled width covers around its axis, with round ends.
Polygons organic_bead(const Polyline &axis, double width);
// And of the paths thick_polyline_to_multi_path() makes of a middle, to within .05 mm of their widths.
Polygons organic_bead(const ThickPolyline &middle);

// The area the beads of a layer cover, found again once a few of them are gone or changed: the unions of groups of
// beads that are all still there are kept from the last time. By the rounding of the unions it may be a nanometre off
// the one found from the start.
class OrganicLayerMaterial
{
public:
    // An axis and its scaled width.
    using Bead = std::pair<Polyline, double>;

    // The union of the beads, in the order they are printed.
    Polygons unite(std::vector<Bead> beads);
    // How many groups the last unite() united, not having them from the time before.
    size_t   united() const { return m_united; }

private:
    struct Group
    {
        std::vector<Bead> beads;
        Polygons          material;
    };

    std::vector<Group> m_groups;
    size_t             m_united = 0;
};

// The beads along the middle of the parts of Organic bodies the walls do not go round, with the widths they are printed
// with, their spacing: a wall cannot go round a part narrower than two lines without running back over its own bead.
// axis_regions are the regions half a line inside the bodies, which the first walls go round, and are left the parts of
// them the walls go round. A bead is as wide as the part, but on a strip narrower than a line wider than the strip by
// strip_widening at most, up to a line, if that is positive.
ThickPolylines organic_body_middles(const Polygons &bodies, ExPolygons &axis_regions, coord_t width,
    coordf_t strip_widening);
// Of the middles of one part, drop those shorter than their beads are wide that lie in what the longer ones print. What
// the dropped ones leave uncovered has an area smaller than bare, all of them together.
void organic_drop_covered_branches(ThickPolylines &middles, double bare);

// Polygons with their bounding boxes, to clip a part only against those near it: a layer of support has thousands of
// parts, the loops of the trees inside its bodies, and clipping each against all the material of the layer would make
// the checks of the layer quadratic in them.
struct NearPolygons
{
    Polygons                 polygons;
    std::vector<BoundingBox> boxes;
    // How far the polygons reach beyond their outline, for touch().
    float                    grow = 0.f;

    void append(Polygons more);
    // The polygons whose boxes overlap any of the boxes. A hole lies inside its contour, so the contour of a hole near a
    // box is near it too.
    Polygons around(const std::vector<BoundingBox> &near) const;
    // Whether the edges of the polygons wind round the point to the left more often than to the right. The signs of the
    // areas do not tell: that of an outline cut at a box, see organic_outlines_into_box(), may differ from that of the
    // whole outline.
    bool hold(const Point &point) const;
    // Whether the part shares area with the polygons grown by grow.
    bool touch(const Polygons &part) const;
};

// The outlines of the islands of a sparse roof its pattern laid no path on, a little less than half a line inside them.
// The lines of the pattern stand on one grid for the whole layer, and an island narrower than their spacing, such as
// the disc of a single tip, may lie between them. An outline shorter than a line is a dot and is left out.
Polylines organic_missed_outlines(const ExPolygons &islands, const ExtrusionEntityCollection &pattern,
    const Flow &flow);

// The parts of a wall axis outside the axes already covered by fill, without dashes: covered
// stretches shorter than the bead width stay in the wall, but not the whole of an axis that short,
// and interior uncovered pieces shorter than it are left to the fill. The parts of a loop that meet
// at its seam are one piece.
Polylines organic_uncovered_wall_parts(const Polyline &axis, const Polygons &covered_axes, coord_t width);

// The parts of a wall axis inside and outside region. A stretch shorter than min_length between two
// parts on the other side joins them, so that the wall does not change its role for a dot. The
// parts of a loop that meet at its seam are one piece.
std::pair<Polylines, Polylines> organic_split_wall_axis(const Polyline &axis, const Polygons &region, coord_t min_length);

// The islands of a sparse interface that a wall of the body, width wide, covers and runs on past: no wider than a line
// and a half, however long, and covered to within a quarter of a line. Printed by itself such an island breaks the wall
// for a bead in its place. One that holds the whole of a wall, as the tip of a thin branch does, is no such island, and
// one that shares area with keep is left out.
Polygons organic_islands_in_walls(const Polygons &islands, const ExtrusionEntityCollection &walls, const Polygons &keep,
    coord_t width);

// The outlines of footing near box, to be offset by delta with join as the whole of footing is offset farther inside
// the box than the offset reaches from an outline, delta or mitered DefaultMiterLimit times delta: each edge of them
// meeting the box kept as it is, each point offset() keeps of them kept by offset() as it keeps it from footing, and
// nothing changed that comes within reach of such an edge grown. The polygons of footing may overlap; offset() is
// taken to grow them as one group, see offset_as_group(), as it grows those of footing near the box.
Polygons organic_footing_near_box(const NearPolygons &footing, const BoundingBox &box, float delta, JoinType join);

// Runs task(i) for each of the weights side by side, the heaviest first: the heaviest layers of a support lie one over
// another, under a roof, and taken in the order of the layers, one or two threads would be left with them at the end.
void parallel_for_heaviest_first(const std::vector<size_t> &weights, const std::function<void(size_t)> &task);

// The outlines cut at box, see ClipperUtils::clip_clipper_polygons_with_subject_bbox(), but those that do not reach
// into it: each point of the box lies inside as many of them as of the outlines, and each edge meeting the box stays as
// it is.
Polygons organic_outlines_into_box(const Polygons &outlines, const BoundingBox &box);

// Whether anything is left of a body, its contour first, taken in by inset.
bool organic_inset_leaves_some(const Polygons &body, float inset);

// The part of an island of a hollow Organic body printed solid, given the solid polygons of its layer: all of an island
// mostly solid, a tip, printed with no wall, or else the solid part two lines inside its outline, where its walls lie.
// walled tells whether the island is printed with a wall.
Polygons organic_solid_fill(const ExPolygon &island, const Polygons &solid, coord_t width, bool &walled);
// What of it the trees inside the bodies take for solid material, see organic_grow_trees_inside_hollow_bodies(): all of
// an island printed with no wall, or the solid part where it is a line wide at least. The rest of the solid part, the
// slivers narrower than a line they take for none of it, is appended to slivers, if given, and the solid part of an
// island with slivers to parts, if given.
Polygons organic_solid_material(const ExPolygon &island, const Polygons &solid, coord_t width, bool &walled,
    Polygons *slivers = nullptr, Polygons *parts = nullptr);
// The slivers of the solid parts of all the islands of bodies, see organic_solid_material().
Polygons organic_solid_slivers(const Polygons &bodies, const Polygons &solid, coord_t width);

// What of the slivers of a hollow Organic layer its paths print, of the solid parts with slivers of the islands of its
// bodies given, see organic_solid_material() and organic_split_solid_islands(): the trees inside the bodies of the
// layer below carry it.
Polygons organic_printed_slivers(const Polygons &parts, const SupportGeneratorLayer &layer, coord_t width);

// The solid parts of the islands of polygons, the bodies of a hollow Organic layer or what its interfaces leave of
// them, as organic_solid_fill() finds them given the solid polygons of the layer, appended to fill: of an island
// printed with a wall, the pieces of it, given the layer, but those lying all in its slivers, see
// SupportGeneratorLayer::solid_slivers, which no tree of the layer reaches, and nothing of them over a tree of the
// layer, which prints its loops there; and none on the print bed. Returns the islands to be printed with a wall.
Polygons organic_split_solid_islands(const Polygons &polygons, const Polygons &solid, coord_t width, Polygons &fill,
    const SupportGeneratorLayer *layer = nullptr);
// Print fill, solid parts of a hollow Organic layer, into dst as spirals of the configured nozzle.
void organic_extrude_solid_fill(ExtrusionEntitiesPtr &dst, const Polygons &fill, const Flow &flow, const PrintConfig &print_config,
    const PrintObjectConfig &object_config);
// Print the solid parts of the islands of polygons, see organic_split_solid_islands(), into dst, see
// organic_extrude_solid_fill(), given their layer as organic_split_solid_islands() takes it. Returns the islands
// printed with a wall.
Polygons organic_extrude_solid_islands(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Polygons &solid, const Flow &flow,
    const PrintConfig &print_config, const PrintObjectConfig &object_config,
    const SupportGeneratorLayer *layer = nullptr);
// Whether the flow of a support path of this role is set to nothing: it prints nothing.
bool support_role_has_no_flow(const PrintObjectConfig &config, ExtrusionRole role);
// The gap a line of the support bridges between two lines of the base, scaled: their spacing for a filled base; for a
// hollow one, which lays none and so takes nothing from the base pattern spacing, one to three support lines by the
// layer height of the object, which the layers of the support keep above its first layer whatever its layer height
// profile; see the definition for why.
coord_t organic_base_span(const PrintObject &object);

// The islands of the support of an object, its extrusions with their width, standing on nothing: neither on the support
// of the layer below nor on the object within the bottom Z distance, or 0.1 mm, below. The first layer stands on the
// bed. Whole islands smaller than min_area are not counted. Returns the print Z of the layer of each island, going up; none on a
// belt printer, whose floor slopes. Before tool ordering, retain any possible material of an unresolved assignment.
// Also counts, whatever min_area, the islands of a few beads that only graze what is below them: those of half to four
// square line widths that meet it, taken 0.01 mm wider as for any touch, over less than a twentieth of one.
// A hollow Organic support also counts the runs of its beads that hang beside a rooted island, as one joined to it
// sideways, inside a hollow body's cavity among them, with a bead-scale test instead of the island-area cutoff: longer
// than a bead and ending in the air or bent, or bridging straight farther than a line between two lines of the base, or
// of a sparse roof than its lines lie apart. for_warning leaves out those of the runs the warning does: at layers
// thicker than a fifth of a line a bead prints farther over nothing than that.
std::vector<coordf_t> floating_support_islands(const PrintObject &object, double min_area, bool for_warning = false);

// The same for the warning, with the final per-layer physical assignments (including mixed sublayers) instead of
// possible pre-ordering material. Merged layer printing supplies the config-layer IDs chosen by the exporter's first
// object layer at each Z; sequential printing uses the object's own layer IDs. A top of an object the prime tower may
// flush into counts with the filament that prints it, each copy the tower flushes into checked on its own.
std::vector<coordf_t> floating_support_islands(const PrintObject &object, double min_area, const ToolOrdering &ordering,
    const std::map<const Layer*, int> &nozzle_layers = {});
bool organic_support_needs_final_check(const PrintObject &object);
// Whether the top surface of a region of the object delivers material from some nozzle variants and none from others:
// only then does the nozzle that prints it decide its footing.
bool organic_top_flow_depends_on_nozzle(const PrintObject &object);
// Whether flushing into the object alone calls for the final check of its warning: switched off, flushing leaves a
// warning that only generating the support again finds anew.
bool organic_support_final_check_ends_with_flushing(const PrintObject &object);
// Whether flushing into the object changes the tops its support may stand on: flushed into, a top prints from a nozzle
// the tool plan picks, and stands where any nozzle delivers material on it.
bool organic_flushing_changes_top_footing(const PrintObject &object);
// The warning that the Organic support of object stands on nothing in places, naming the object and the first heights
// of PrintObject::organic_support_heights(), and how many places there are where it has more heights, or none where it
// keeps none.
std::string organic_support_warning_message(const PrintObject &object);
// heights holds a height for each place that stands on nothing.
void organic_update_support_warning(PrintObject &object, std::vector<coordf_t> heights);
// Adds the heights found for one copy of an object to those found for others, both going up. The copies share the
// support: a place counts once, however many of them it stands on nothing over, so of the copies the one with the most
// places at a height counts there.
void organic_add_copy_heights(std::vector<coordf_t> &heights, const std::vector<coordf_t> &copy_heights);
// The warning of an Organic support loaded with its object, which keeps none: what stands on nothing is found again as
// generating the support finds it, after dropping its crumbs.
void organic_update_loaded_support_warning(PrintObject &object);
// The warning of an object that takes over the layers of an identical one, see PrintObject::copy_layers_from_shared_object(),
// and so generates no support of its own: found on the layers it shares where the other object has one.
void organic_update_shared_support_warning(PrintObject &object);

// What an instance of an object with Organic support prints of the fills of its first support layer, by these fills and
// the instance, where it is not all of them, see organic_join_flanges().
using OrganicJoinedFlanges =
    std::map<std::pair<const ExtrusionEntityCollection*, const PrintInstance*>, ExtrusionEntityCollection>;

// The support of an object is generated without knowing the other objects or where its instances stand, so the flanges
// of supports close to each other overlap on the bed. Printing by layers, solid flanges that overlap print as one area,
// with the first in the order given, where the filament, the first layer flow, the flow ratios in effect and the first
// layer density are the same. Else an instance leaves out what the support of another one covers there: a base gives
// way to the interfaces of all the others, and what is left to share goes to the first in the order given, but for a
// support of another style, which is printed whole. Of two solid flanges of different filaments, each leaves out what
// stands on the other, but for a raft of three layers or more, whose layers keep no islands. Printing by objects, only
// what is printed already can take the place. A solid flange gets its outline along what it gives way to. flushed tells
// the filaments the layer on the bed flushes into the supports of one or the other role, from 0, or -1.
using OrganicFlushedFilament = std::function<int(const PrintObject &object, ExtrusionRole role)>;
OrganicJoinedFlanges organic_join_flanges(const std::vector<const PrintInstance*> &ordering, bool by_object,
    const OrganicFlushedFilament &flushed = {});
// The layer of the support of an object that lies on the bed, or null. Where those of two objects overlap,
// organic_join_flanges() lets an Organic one give way to what is printed before it, or to any other style printed by
// layer.
const SupportLayer* support_layer_on_bed(const PrintObject &object);

// Saved diagnostics of completed support steps, including slices reused from cache.
std::vector<PrintBase::SlicingStatus> organic_support_warning_statuses(const Print &print);

// The area below which an island of the support is a sliver the union of its beads leaves apart from them, not a bead:
// even a dot covers the disc of its width, about three quarters of the width squared.
double organic_sliver_area(const PrintObject &object);

// Drop the crumbs of the support of an object, the islands of its extrusions standing on nothing, as
// floating_support_islands() finds them, that are smaller than max_area or, outside a raft, have nothing over them,
// neither the support of the next layer nor the model within the top Z distance, but for a tenth of a line along their
// edge: going up, so that a crumb standing on a crumb goes too. Ironing holds nothing and goes with the contact it
// smooths. Bed-only base
// appendages that carry no contact before joining rooted support can also be dropped, and so can the dots of a hollow
// base, base paths no longer than they are wide, whose axis lies over nothing, and its stubs, base paths up to three
// times as long that hang loose beside a wall where nothing needs them. Returning unloaded walls are shortened while
// preserving wall continuity. The lines of a sparse roof running round over nothing go straight between their bearings
// or are left out there. Returns the number of removed islands, dots, stubs and trimmed paths. With floating,
// also appends what is left standing on nothing as floating_support_islands(object, max_area, true) would find it for
// the warning, without going over the layers again. With read_model, also tells whether it looked for the paths of the
// model near the support, which it does only where some support stands on no support below and the model lies near it:
// else other paths of the model, which keep within its slices, cannot change what it does. Where they may not,
// contoured in Z, fuzzy or of the sacrificial layer over a counterbore, any look at the model counts.
size_t remove_floating_support_crumbs(PrintObject &object, double max_area, std::vector<coordf_t> *floating = nullptr,
    bool *read_model = nullptr);

// Organic: splice each loop whose axis lies within a line of a wall into the closest wall, which runs to the loop, around it
// and back: the bottom of a tree leaning into a wall then prints with it, beside the part of it already printed, rather
// than as a short path of its own after a travel. Returns the loops touching no wall.
Polylines organic_splice_loops_into_walls(Polylines &walls, Polylines loops, coord_t width);

// Organic, with a hollow base and the number of walls chosen by the area of a body: going up, mark the bodies of the base
// layers that get a second wall in SupportGeneratorLayer::double_walls, those large enough on the bed, the first layer
// or no body at all, as on the model, and those whose second wall lies on a second wall below. A body's area alone
// flickers around the threshold from layer to layer, and a second wall over a body of one wall below prints in the air.
// throw_on_cancel, if set, is called at each layer.
void organic_mark_double_walls(const SupportGeneratorLayersPtr &base_layers, const SupportParameters &support_params,
    const std::function<void()> &throw_on_cancel = {});

// Removes the paths of a collected support layer shorter than a quarter of their bead width and of the line width, except
// those joining two other paths: printed as a dot after a travel of its own, such a path adds next to nothing to the layer.
void organic_remove_dots(ExtrusionEntityCollection &collection, coord_t width);

} // namespace Slic3r
