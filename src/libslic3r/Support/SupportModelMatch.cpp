#include "SupportModelMatch.hpp"

#include "SupportParameters.hpp"
#include "../AABBTreeLines.hpp"
#include "../BoundingBox.hpp"
#include "../ClipperUtils.hpp"
#include "../ExtrusionEntity.hpp"
#include "../ExtrusionEntityCollection.hpp"
#include "../FilamentMixer.hpp"
#include "../Layer.hpp"
#include "../Line.hpp"
#include "../Point.hpp"
#include "../Polygon.hpp"
#include "../Polyline.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Slicing.hpp"
#include "../Surface.hpp"
#include "../SurfaceCollection.hpp"
#include "../libslic3r.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <utility>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

namespace Slic3r {

namespace {

// Marks a stretch of a support base path that stays with the support filament.
constexpr unsigned int no_filament = std::numeric_limits<unsigned int>::max();

// Model area facing a support layer and the zero based filament that prints it.
struct FacingArea
{
    unsigned int                        filament;
    AABBTreeLines::LinesDistancer<Line> border;
};

// How far above and below a support layer a model surface counts as facing it.
struct Reach
{
    coordf_t above;
    coordf_t below;
};

// The support interface and the support ironing are matched as a whole, the support base only
// where it touches the model.
bool is_interface(ExtrusionRole role) { return role == erSupportMaterialInterface || role == erIroning; }

void collect_roles(const ExtrusionEntity &entity, bool &has_interface, bool &has_base)
{
    if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection*>(&entity)) {
        for (const ExtrusionEntity *child : collection->entities)
            collect_roles(*child, has_interface, has_base);
    } else
        (is_interface(entity.role()) ? has_interface : has_base) = true;
}

// Zero based physical filament of a one based filament slot. A mixed slot gives its largest
// component: tool ordering picks a component per layer, which is not known yet.
unsigned int physical_filament(const PrintConfig &config, int slot)
{
    unsigned int filament = unsigned(std::max(slot, 1) - 1);
    if (filament < config.filament_is_mixed.values.size() && config.filament_is_mixed.values[filament]) {
        const std::vector<unsigned int> components = parse_mixed_components(config.filament_mixed_components.get_at(filament));
        if (! components.empty()) {
            const std::vector<double> ratios = parse_mixed_ratios(config.filament_mixed_sublayer_ratios.get_at(filament), components.size());
            filament = std::max(components[std::max_element(ratios.begin(), ratios.end()) - ratios.begin()], 1u) - 1;
        }
    }
    return filament;
}

// One based filament slot a region prints a fill surface with, as region_filament() in
// ToolOrdering.cpp picks it for the extrusions.
int surface_filament(const PrintRegionConfig &config, SurfaceType type)
{
    switch (type) {
    case stTop:          return config.top_surface_filament_id;
    case stBottom:       return config.bottom_surface_filament_id;
    case stInternal:
    case stInternalVoid: return config.sparse_infill_filament_id;
    default:             return config.internal_solid_filament_id;
    }
}

// Adds the slices of the object layer inside the bounding box, by the filament that prints them.
// The walls count as outer walls: an inner wall of another filament is not told apart.
void add_layer_areas(const Layer &layer, const BoundingBox &bbox, std::map<unsigned int, Polygons> &areas)
{
    const PrintConfig &print_config = layer.object()->print()->config();
    for (const LayerRegion *layerm : layer.regions()) {
        if (layerm->slices.empty())
            continue;
        const PrintRegionConfig &config = layerm->region().config();
        auto add = [&areas, &bbox, &print_config](int slot, const Polygons &polygons) {
            if (Polygons clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(polygons, bbox); ! clipped.empty())
                polygons_append(areas[physical_filament(print_config, slot)], std::move(clipped));
        };
        const Polygons slices = to_polygons(layerm->slices.surfaces);
        const int      wall   = config.outer_wall_filament_id;
        if (wall == config.top_surface_filament_id && wall == config.bottom_surface_filament_id &&
            wall == config.internal_solid_filament_id && wall == config.sparse_infill_filament_id) {
            add(wall, slices);
            continue;
        }
        for (const Surface &surface : layerm->fill_surfaces.surfaces)
            add(surface_filament(config, surface.surface_type), to_polygons(surface));
        add(wall, diff(slices, to_polygons(layerm->fill_surfaces.surfaces)));
    }
}

// The model areas within reach above and below the support layer, each with its filament.
// Support lies below the model it carries or on the model it stands on, so the object layers
// are stacked nearest first, and each takes the area that no nearer layer covers.
std::vector<FacingArea> facing_areas(const PrintObject &object, const SupportLayer &support_layer, const Reach &reach, const BoundingBox &bbox)
{
    const coordf_t bottom_z = support_layer.bottom_z();
    const coordf_t top_z    = support_layer.print_z;
    std::vector<std::pair<coordf_t, const Layer*>> facing;
    for (const Layer *layer : object.layers()) {
        if (layer->bottom_z() > top_z - EPSILON) {
            const coordf_t distance = std::max(0., layer->bottom_z() - top_z);
            if (distance > reach.above)
                break;
            facing.emplace_back(distance, layer);
        } else if (layer->print_z < bottom_z + EPSILON && bottom_z - layer->print_z <= reach.below)
            facing.emplace_back(std::max(0., bottom_z - layer->print_z), layer);
    }
    std::stable_sort(facing.begin(), facing.end(), [](const auto &l, const auto &r) { return l.first < r.first; });

    std::map<unsigned int, Polygons> areas;
    Polygons                         covered;
    for (const auto &[distance, layer] : facing) {
        std::map<unsigned int, Polygons> layer_areas;
        add_layer_areas(*layer, bbox, layer_areas);
        Polygons layer_covered;
        for (auto &[filament, polygons] : layer_areas) {
            polygons_append(layer_covered, polygons);
            polygons_append(areas[filament], covered.empty() ? std::move(polygons) : diff(polygons, covered));
        }
        polygons_append(covered, std::move(layer_covered));
    }

    std::vector<FacingArea> out;
    for (const auto &[filament, polygons] : areas)
        if (Lines border = to_lines(union_(polygons)); ! border.empty())
            out.push_back({ filament, AABBTreeLines::LinesDistancer<Line>(std::move(border)) });
    return out;
}

// A stretch of a path and the filament it goes to.
struct Piece
{
    unsigned int filament;
    Points       points;
    double       length;
};

// Splits the path where it crosses from the area of one filament to that of another.
// A stretch of an interface path outside of every area, such as a margin around the model, joins
// the nearest one. A stretch of a base path stays with the support filament unless the model is
// right above or below it. Returns false if the whole path stays with the support filament.
bool split_path(const ExtrusionPath &path, const std::vector<FacingArea> &areas, std::vector<Piece> &pieces)
{
    const bool   whole  = is_interface(path.role());
    // A base path next to the border of an area still touches the model with half of its width.
    const double margin = whole ? std::numeric_limits<double>::max() : 0.5 * scale_(path.width);
    // The filament of the area the point is in, or of the nearest one.
    auto filament_at = [&areas, margin](const Point &point) {
        unsigned int filament = no_filament;
        double       nearest  = margin;
        for (const FacingArea &area : areas)
            if (const double distance = area.border.distance_from_lines<true>(point); distance < nearest) {
                nearest  = distance;
                filament = area.filament;
            }
        return filament;
    };

    pieces.clear();
    bool         matched = false;
    // A stretch of an interface path outside of the areas is tested at this spacing, as nothing else splits it.
    const double step    = scale_(2.);
    const Points points  = path.polyline.to_polyline().points;
    for (size_t i = 1; i < points.size(); ++ i) {
        const Line   line(points[i - 1], points[i]);
        const double length = line.length();
        if (length < SCALED_EPSILON)
            continue;
        // Distances along the segment at which it may change filament.
        std::vector<double> cuts;
        if (whole)
            for (double cut = step; cut < length; cut += step)
                cuts.emplace_back(cut);
        for (const FacingArea &area : areas)
            for (const auto &intersection : area.border.intersections_with_line<false>(line))
                cuts.emplace_back(std::min(length, (intersection.first - line.a).cast<double>().norm()));
        cuts.emplace_back(length);
        std::sort(cuts.begin(), cuts.end());

        const Vec2d direction = (line.b - line.a).cast<double>() / length;
        Point       from      = line.a;
        double      from_cut  = 0.;
        bool        extends   = false;
        for (const double cut : cuts) {
            if (cut - from_cut < SCALED_EPSILON && cut < length)
                continue;
            const Point        to       = cut < length ? Point(line.a + (direction * cut).cast<coord_t>()) : line.b;
            const unsigned int filament = filament_at(Point((from + to) / 2));
            matched |= filament != no_filament;
            if (pieces.empty() || pieces.back().filament != filament) {
                pieces.push_back({ filament, { from, to }, cut - from_cut });
            } else {
                // Keep a straight segment free of points where it stays with its filament.
                if (extends)
                    pieces.back().points.back() = to;
                else
                    pieces.back().points.emplace_back(to);
                pieces.back().length += cut - from_cut;
            }
            extends  = true;
            from     = to;
            from_cut = cut;
        }
    }
    if (! matched) {
        pieces.clear();
        return false;
    }

    // A piece shorter than the extrusion is wide is no reason to change the tool: it joins the
    // longer of its neighbors.
    const double min_length = scale_(path.width);
    for (size_t i = 0; i < pieces.size(); ++ i)
        if (pieces[i].length < min_length) {
            const Piece *prev = i > 0 ? &pieces[i - 1] : nullptr;
            const Piece *next = i + 1 < pieces.size() ? &pieces[i + 1] : nullptr;
            if (prev != nullptr || next != nullptr)
                pieces[i].filament = (next == nullptr || (prev != nullptr && prev->length >= next->length) ? prev : next)->filament;
        }
    // Join the neighbors that ended up with the same filament.
    size_t last = 0;
    for (size_t i = 1; i < pieces.size(); ++ i)
        if (pieces[i].filament == pieces[last].filament) {
            pieces[last].points.insert(pieces[last].points.end(), pieces[i].points.begin() + 1, pieces[i].points.end());
            pieces[last].length += pieces[i].length;
        } else if (++ last != i)
            pieces[last] = std::move(pieces[i]);
    pieces.resize(last + 1);
    if (std::none_of(pieces.begin(), pieces.end(), [](const Piece &piece) { return piece.filament != no_filament; }))
        pieces.clear();
    return ! pieces.empty();
}

// Moves the matched extrusions of the collection out, by filament. What stays with the support
// filaments keeps its place: an entity the model does not touch is left as it is, and of one it
// touches in part, the rest stays as paths.
class Matcher
{
public:
    // Each set of areas is empty if nothing of its kind is to be matched.
    Matcher(std::vector<FacingArea> interface_areas, std::vector<FacingArea> contact_areas) :
        m_interface_areas(std::move(interface_areas)), m_contact_areas(std::move(contact_areas)) {}

    void match(ExtrusionEntityCollection &collection)
    {
        ExtrusionEntitiesPtr kept;
        kept.reserve(collection.entities.size());
        for (ExtrusionEntity *entity : collection.entities) {
            if (auto *child = dynamic_cast<ExtrusionEntityCollection*>(entity)) {
                this->match(*child);
                if (child->entities.empty())
                    delete entity;
                else
                    kept.emplace_back(entity);
            } else if (this->match(*entity, kept))
                delete entity;
            else
                kept.emplace_back(entity);
        }
        collection.entities = std::move(kept);
    }

    std::map<unsigned int, ExtrusionPaths> matched;

private:
    // Returns true if the entity is replaced by what was added to matched and to rest.
    bool match(const ExtrusionEntity &entity, ExtrusionEntitiesPtr &rest)
    {
        const std::vector<FacingArea> &areas = is_interface(entity.role()) ? m_interface_areas : m_contact_areas;
        if (areas.empty())
            return false;
        std::vector<const ExtrusionPath*> paths;
        if (const auto *path = dynamic_cast<const ExtrusionPath*>(&entity))
            paths.emplace_back(path);
        else if (const auto *multi_path = dynamic_cast<const ExtrusionMultiPath*>(&entity))
            for (const ExtrusionPath &path : multi_path->paths)
                paths.emplace_back(&path);
        else if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(&entity))
            for (const ExtrusionPath &path : loop->paths)
                paths.emplace_back(&path);
        else
            return false;

        if (areas.size() == 1 && is_interface(entity.role())) {
            // The whole interface faces one filament.
            for (const ExtrusionPath *path : paths)
                this->matched[areas.front().filament].emplace_back(*path);
            return true;
        }

        std::vector<std::vector<Piece>> pieces(paths.size());
        bool                            any = false;
        for (size_t i = 0; i < paths.size(); ++ i)
            any |= split_path(*paths[i], areas, pieces[i]);
        if (! any)
            return false;
        for (size_t i = 0; i < paths.size(); ++ i) {
            if (pieces[i].empty())
                // The model does not touch this path of the entity.
                rest.emplace_back(paths[i]->clone());
            for (Piece &piece : pieces[i]) {
                ExtrusionPath split(Polyline3(Polyline(std::move(piece.points))), *paths[i]);
                if (piece.filament == no_filament)
                    rest.emplace_back(new ExtrusionPath(std::move(split)));
                else
                    this->matched[piece.filament].emplace_back(std::move(split));
            }
        }
        return true;
    }

    std::vector<FacingArea> m_interface_areas;
    std::vector<FacingArea> m_contact_areas;
};

void match_layer(SupportLayer &support_layer, const PrintObject &object, const Reach &interface_reach, const Reach &contact_reach)
{
    bool has_interface = false;
    bool has_base      = false;
    collect_roles(support_layer.support_fills, has_interface, has_base);
    if (! has_interface && ! has_base)
        return;

    Points points;
    support_layer.support_fills.collect_points(points);
    BoundingBox bbox(points);
    bbox.offset(scale_(1.));
    Matcher matcher(has_interface ? facing_areas(object, support_layer, interface_reach, bbox) : std::vector<FacingArea>(),
                    has_base      ? facing_areas(object, support_layer, contact_reach, bbox)   : std::vector<FacingArea>());
    matcher.match(support_layer.support_fills);
    for (auto &[filament, paths] : matcher.matched) {
        auto *collection = new MatchedSupport(filament);
        collection->append(std::move(paths));
        support_layer.support_fills.entities.emplace_back(collection);
    }
}

} // namespace

void match_support_to_model(PrintObject &object, const std::function<void()> &throw_on_cancel)
{
    const SlicingParameters &slicing       = object.slicing_parameters();
    const int                top_layers    = std::max({ 0, object.config().support_interface_top_layers.value, int(slicing.interface_raft_layers) });
    const int                bottom_layers = std::max(0, number_of_support_interface_bottom_layers(object.config()));
    const coordf_t           gap_above     = std::max(slicing.gap_support_object, slicing.gap_raft_object);
    const coordf_t           gap_below     = slicing.gap_object_support;
    // How far from a support layer a model surface is that its interface carries or stands on:
    // the interface layers in between, one layer more for a contact Z distance rounded up to
    // whole layers, and the contact Z distance.
    auto reach = [&slicing](int interface_layers, coordf_t gap) {
        return interface_layers > 0 ? (interface_layers + 1) * slicing.max_suport_layer_height + gap + EPSILON : -1.;
    };
    const Reach interface_reach { reach(top_layers, gap_above), reach(bottom_layers, gap_below) };

    SupportLayerPtrs &support_layers = object.support_layers();
    tbb::parallel_for(tbb::blocked_range<size_t>(0, support_layers.size()),
        [&object, &support_layers, &interface_reach, &throw_on_cancel, top_layers, bottom_layers, gap_above, gap_below](const tbb::blocked_range<size_t> &range) {
            for (size_t i = range.begin(); i < range.end(); ++ i) {
                throw_on_cancel();
                // The support base touches the model where it has no interface. It is matched as
                // deep as an interface would be, and at least over the layer next to the model:
                // down to the layer that the model leaves no room above for as many layers again,
                // each of them the contact Z distance away from it.
                const SupportLayer &layer = *support_layers[i];
                const size_t        above = std::max(1, top_layers);
                const size_t        below = std::max(1, bottom_layers);
                const Reach contact_reach {
                    (i + above < support_layers.size() ? support_layers[i + above]->print_z - layer.print_z : above * layer.height) + gap_above - EPSILON,
                    (i >= below ? layer.bottom_z() - support_layers[i - below]->bottom_z() : below * layer.height) + gap_below - EPSILON
                };
                match_layer(*support_layers[i], object, interface_reach, contact_reach);
            }
        });
}

} // namespace Slic3r
