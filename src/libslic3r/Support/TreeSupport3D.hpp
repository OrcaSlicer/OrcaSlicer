// Tree supports by Thomas Rahm, losely based on Tree Supports by CuraEngine.
// Original source of Thomas Rahm's tree supports:
// https://github.com/ThomasRahm/CuraEngine
//
// Original CuraEngine copyright:
// Copyright (c) 2021 Ultimaker B.V.
// CuraEngine is released under the terms of the AGPLv3 or higher.

#ifndef slic3r_TreeSupport_hpp
#define slic3r_TreeSupport_hpp

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "SupportLayer.hpp"
#include "SupportParameters.hpp"
#include "TreeModelVolumes.hpp"
#include "TreeSupportCommon.hpp"

#include "../Point.hpp"
#include "libslic3r/libslic3r.h"

#include <Eigen/Geometry>
#include <boost/container/small_vector.hpp>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <cstddef>
#include <optional>
#include <utility>
#include <deque>
#include <vector>
#include <functional>

namespace Slic3r { class TreeSupport; }


// #define TREE_SUPPORT_SHOW_ERRORS

#ifdef SLIC3R_TREESUPPORTS_PROGRESS
    // The various stages of the process can be weighted differently in the progress bar.
    // These weights are obtained experimentally using a small sample size. Sensible weights can differ drastically based on the assumed default settings and model.
    #define TREE_PROGRESS_TOTAL 10000
    #define TREE_PROGRESS_PRECALC_COLL TREE_PROGRESS_TOTAL * 0.1
    #define TREE_PROGRESS_PRECALC_AVO TREE_PROGRESS_TOTAL * 0.4
    #define TREE_PROGRESS_GENERATE_NODES TREE_PROGRESS_TOTAL * 0.1
    #define TREE_PROGRESS_AREA_CALC TREE_PROGRESS_TOTAL * 0.3
    #define TREE_PROGRESS_DRAW_AREAS TREE_PROGRESS_TOTAL * 0.1
    #define TREE_PROGRESS_GENERATE_BRANCH_AREAS TREE_PROGRESS_DRAW_AREAS / 3
    #define TREE_PROGRESS_SMOOTH_BRANCH_AREAS TREE_PROGRESS_DRAW_AREAS / 3
    #define TREE_PROGRESS_FINALIZE_BRANCH_AREAS TREE_PROGRESS_DRAW_AREAS / 3
#endif // SLIC3R_TREESUPPORTS_PROGRESS

namespace Slic3r
{

// Forward declarations
class Print;
class PrintObject;
struct SlicingParameters;

namespace TreeSupport3D
{


struct AreaIncreaseSettings
{
    AreaIncreaseSettings(
        TreeModelVolumes::AvoidanceType type = TreeModelVolumes::AvoidanceType::Fast, coord_t increase_speed = 0, 
        bool increase_radius = false, bool no_error = false, bool use_min_distance = false, bool move = false) :
        increase_speed{ increase_speed }, type{ type }, increase_radius{ increase_radius }, no_error{ no_error }, use_min_distance{ use_min_distance }, move{ move } {}

    coord_t         increase_speed;
    // Packing for smaller memory footprint of SupportElementState && SupportElementMerging
    TreeModelVolumes::AvoidanceType type;
    bool            increase_radius  : 1;
    bool            no_error         : 1;
    bool            use_min_distance : 1;
    bool            move             : 1;
    bool operator==(const AreaIncreaseSettings& other) const
    {
        return type             == other.type               &&
               increase_speed   == other.increase_speed     &&
               increase_radius  == other.increase_radius    &&
               no_error         == other.no_error           &&
               use_min_distance == other.use_min_distance   &&
               move             == other.move;
    }
};

#define TREE_SUPPORTS_TRACK_LOST

// C++17 does not support in place initializers of bit values, thus a constructor zeroing the bits is provided.
struct SupportElementStateBits {
    SupportElementStateBits() :
        to_buildplate(false),
        to_model_gracious(false),
        use_min_xy_dist(false),
        supports_roof(false),
        can_use_safe_radius(false),
        skip_ovalisation(false),
#ifdef TREE_SUPPORTS_TRACK_LOST
        lost(false),
        verylost(false),
#endif // TREE_SUPPORTS_TRACK_LOST
        deleted(false),
        marked(false)
        {}

    /*!
     * \brief The element trys to reach the buildplate
     */
    bool to_buildplate : 1;

    /*!
     * \brief Will the branch be able to rest completely on a flat surface, be it buildplate or model ?
     */
    bool to_model_gracious : 1;

    /*!
     * \brief Whether the min_xy_distance can be used to get avoidance or similar. Will only be true if support_xy_overrides_z=Z overrides X/Y.
     */
    bool use_min_xy_dist : 1;

    /*!
     * \brief True if this Element or any parent (element above) provides support to a support roof.
     */
    bool supports_roof : 1;

    /*!
     * \brief An influence area is considered safe when it can use the holefree avoidance <=> It will not have to encounter holes on its way downward.
     */
    bool can_use_safe_radius : 1;

    /*!
     * \brief Skip the ovalisation to parent and children when generating the final circles.
     */
    bool skip_ovalisation : 1;

#ifdef TREE_SUPPORTS_TRACK_LOST
    // Likely a lost branch, debugging information.
    bool lost : 1;
    bool verylost : 1;
#endif // TREE_SUPPORTS_TRACK_LOST

    // Not valid anymore, to be deleted.
    bool deleted : 1;

    // General purpose flag marking a visited element.
    bool marked : 1;
};

struct SupportElementState : public SupportElementStateBits
{
    int type = 0;
    coordf_t radius = 0;
    float print_z = 0;

    /*!
     * \brief The layer this support elements wants reach
     */
    LayerIndex  target_height;

    /*!
     * \brief The position this support elements wants to support on layer=target_height
     */
    Point       target_position;

    /*!
     * \brief The next position this support elements wants to reach. NOTE: This is mainly a suggestion regarding direction inside the influence area.
     */
    Point       next_position;

    /*!
     * \brief The next height this support elements wants to reach
     */
    LayerIndex  layer_idx;

    /*!
     * \brief The Effective distance to top of this element regarding radius increases and collision calculations.
     */
    uint32_t    effective_radius_height;

    /*!
     * \brief The amount of layers this element is below the topmost layer of this branch.
     */
    uint32_t    distance_to_top;

    /*!
     * \brief The resulting center point around which a circle will be drawn later.
     * Will be set by setPointsOnAreas
     */
    Point result_on_layer { std::numeric_limits<coord_t>::max(), std::numeric_limits<coord_t>::max() };
    bool  result_on_layer_is_set() const { return this->result_on_layer != Point{ std::numeric_limits<coord_t>::max(), std::numeric_limits<coord_t>::max() }; }
    void  result_on_layer_reset() { this->result_on_layer = Point{ std::numeric_limits<coord_t>::max(), std::numeric_limits<coord_t>::max() }; }
    /*!
     * \brief The amount of extra radius we got from merging branches that could have reached the buildplate, but merged with ones that can not.
     */
    coord_t     increased_to_model_radius; // how much to model we increased only relevant for merging

    /*!
     * \brief Counter about the times the elephant foot was increased. Can be fractions for merge reasons.
     */
    double      elephant_foot_increases;

    /*!
     * \brief The element tries to not move until this dtt is reached, is set to 0 if the element had to move.
     */
    uint32_t    dont_move_until;

    /*!
     * \brief Number of pending roof/contact recovery slices from this node downward, including this node.
     */
    uint32_t    missing_roof_layers = 0;

    /*!
     * \brief Contact/interface depth that this node should recover when missing_roof_layers > 0.
     */
    uint32_t    roof_recovery_dtt = 0;

    void set_pending_roof_recovery(uint32_t pending_layers, uint32_t recovery_depth)
    {
        this->missing_roof_layers = pending_layers;
        this->roof_recovery_dtt = pending_layers > 0 ? recovery_depth : 0;
    }

    // called by increase_single_area() and increaseAreas()
    [[nodiscard]] static SupportElementState propagate_down(const SupportElementState &src)
    {
        SupportElementState dst{ src };
        ++ dst.distance_to_top;
        -- dst.layer_idx;
        if (dst.has_pending_roof_recovery()) {
            -- dst.missing_roof_layers;
            ++ dst.roof_recovery_dtt;
        }
        // set to invalid as we are a new node on a new layer
        dst.result_on_layer_reset();
        dst.skip_ovalisation = false;
        return dst;
    }

    [[nodiscard]] bool locked() const { return this->distance_to_top < this->dont_move_until; }
    [[nodiscard]] bool has_pending_roof_recovery() const { return this->missing_roof_layers > 0; }
};

/*!
 * \brief Get the Distance to top regarding the real radius this part will have. This is different from distance_to_top, which is can be used to calculate the top most layer of the branch.
 * \param elem[in] The SupportElement one wants to know the effectiveDTT
 * \return The Effective DTT.
 */
[[nodiscard]] inline size_t getEffectiveDTT(const TreeSupportSettings &settings, const SupportElementState &elem)
{
    return elem.effective_radius_height < settings.increase_radius_until_layer ? 
        (elem.distance_to_top < settings.increase_radius_until_layer ? elem.distance_to_top : settings.increase_radius_until_layer) : 
        elem.effective_radius_height;
}

/*!
 * \brief Get the Radius, that this element will have.
 * \param elem[in] The Element.
 * \return The radius the element has.
 */
[[nodiscard]] inline coord_t support_element_radius(const TreeSupportSettings &settings, const SupportElementState &elem)
{ 
    return settings.getRadius(getEffectiveDTT(settings, elem), elem.elephant_foot_increases);
}

/*!
 * \brief Get the collision Radius of this Element. This can be smaller then the actual radius, as the drawAreas will cut off areas that may collide with the model.
 * \param elem[in] The Element.
 * \return The collision radius the element has.
 */
[[nodiscard]] inline coord_t support_element_collision_radius(const TreeSupportSettings &settings, const SupportElementState &elem)
{
    return settings.getRadius(elem.effective_radius_height, elem.elephant_foot_increases);
}

// Which of two merging branches moves to the other, and how far: the one with the smaller collision radius, by no more
// than it is thinner, so that the other covers it where it stood.
struct BranchMergeReach
{
    bool    first_moves;
    coord_t distance;
};

// A branch beside the model keeps a small collision radius while its body grows on, so of equal collision radii the
// thinner branch is to move, and a branch thicker than the other in spite of its smaller collision radius gets no such
// reach: its body would hang beside the layer below.
[[nodiscard]] inline BranchMergeReach branch_merge_reach(const TreeSupportSettings &settings,
    const SupportElementState &first, const SupportElementState &second)
{
    const coord_t first_radius     = support_element_radius(settings, first);
    const coord_t second_radius    = support_element_radius(settings, second);
    const coord_t first_collision  = support_element_collision_radius(settings, first);
    const coord_t second_collision = support_element_collision_radius(settings, second);
    const bool    first_moves      = first_collision == second_collision ? first_radius <= second_radius :
                                                                           first_collision < second_collision;
    const coord_t thinner_by       = first_moves ? second_radius - first_radius : first_radius - second_radius;
    return { first_moves, std::max(coord_t(0), thinner_by) };
}

struct SupportElement
{
    using ParentIndices =
#ifdef NDEBUG
        // To reduce memory allocation in release mode.
        boost::container::small_vector<int32_t, 4>;
#else // NDEBUG
        // To ease debugging.
        std::vector<int32_t>;
#endif // NDEBUG

//    SupportElement(const SupportElementState &state) : SupportElementState(state) {}
    SupportElement(const SupportElementState &state, Polygons &&influence_area) : state(state), influence_area(std::move(influence_area)) {}
    SupportElement(const SupportElementState &state, ParentIndices &&parents, Polygons &&influence_area) :
        state(state), parents(std::move(parents)), influence_area(std::move(influence_area)) {}

    SupportElementState         state;

    /*!
     * \brief All elements in the layer above the current one that are supported by this element
     */
    ParentIndices               parents;

    /*!
     * \brief The resulting influence area.
     * Will only be set in the results of createLayerPathing, and will be nullptr inside!
     */
    Polygons                    influence_area;
};

using SupportElements = std::deque<SupportElement>;

struct SupportElementInfluenceAreas {
    // All influence areas: both to build plate and model.
    Polygons                        influence_areas;
    // Influence areas just to build plate.
    Polygons                        to_bp_areas;
    // Influence areas just to model.
    Polygons                        to_model_areas;

    void clear() {
        this->influence_areas.clear();
        this->to_bp_areas.clear();
        this->to_model_areas.clear();
    }
};

struct SupportElementMerging {
    SupportElementState                     state;
    /*!
     * \brief All elements in the layer above the current one that are supported by this element
     */
    SupportElement::ParentIndices           parents;

    SupportElementInfluenceAreas            areas;
    // Bounding box of all influence areas.
    Eigen::AlignedBox<coord_t, 2>           bbox_data;

    const Eigen::AlignedBox<coord_t, 2>&    bbox() const { return bbox_data;}
    const Point                             centroid() const { return (bbox_data.min() + bbox_data.max()) / 2; }
    void                                    set_bbox(const BoundingBox& abbox)
        {
            const Point eps{ coord_t(SCALED_EPSILON), coord_t(SCALED_EPSILON) };
            bbox_data = { abbox.min - eps, abbox.max + eps };
        }

    // Called by the AABBTree builder to get an index into the vector of source elements.
    // Not needed, thus zero is returned.
    static size_t                           idx() { return 0; }
};

// Merges src into dst where the two may be one branch and a body of the one with the larger collision radius covers the
// other, see branch_merge_reach(), and tells whether it did, which leaves src empty. Both are influence areas of
// layer_idx - 1.
bool merge_influence_areas_two_elements(const TreeModelVolumes &volumes, const TreeSupportSettings &config,
    LayerIndex layer_idx, SupportElementMerging &dst, SupportElementMerging &src);
// Merge the branches of a layer that may merge, see merge_influence_areas_two_elements(). Those merged into others are
// left empty.
void merge_influence_areas(const TreeModelVolumes &volumes, const TreeSupportSettings &config, LayerIndex layer_idx,
    std::vector<SupportElementMerging> &influence_areas, std::function<void()> throw_on_cancel);

// Propagate and validate the influence area of one branch for the next layer down.
[[nodiscard]] std::optional<SupportElementState> increase_single_area(const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, const AreaIncreaseSettings &settings, LayerIndex layer_idx,
    const SupportElement &parent, const Polygons &relevant_offset, Polygons &to_bp_data,
    Polygons &to_model_data, Polygons &increased, coord_t overspeed);

[[nodiscard]] inline coord_t support_element_radius(const TreeSupportSettings &settings, const SupportElement &elem)
{
    return support_element_radius(settings, elem.state);
}

[[nodiscard]] inline coord_t support_element_collision_radius(const TreeSupportSettings &settings, const SupportElement &elem)
{
    return support_element_collision_radius(settings, elem.state);
}

// Turn the top layers of a branch path, whose tip could not get its roof layers directly,
// into roofs. slices holds the branch slices from layer_begin up.
void recover_pending_branch_roofs(InterfacePlacer &interface_placer, const std::vector<const SupportElement*> &branch_path,
    LayerIndex layer_begin, std::vector<Polygons> &slices);

// Remove whole roof parts fully covered by a continuing branch, preserving bottom interfaces, as the layers record
// them, and walls they carry.
// Of a sparse roof, between the lines of which the branch would hang, and of one that prints with another filament than
// the base, which a branch hardly holds to, also what the branch covers of a part, with the strip narrower than a line
// by which the body of the layer reaches past the branch above.
// own_filament: the interface prints with another filament than the base, which would stick to the model.
// The layers of the base interfaces, which print as the bodies do, lose their record of the bottom interfaces then.
// beside, if set, runs meanwhile. It may change the polygons of intermediate_layers, but nothing of the roofs.
void organic_remove_roofs_inside_branches(SupportGeneratorLayersPtr &top_contacts,
    SupportGeneratorLayersPtr &interface_layers, SupportGeneratorLayersPtr &base_interface_layers,
    const SupportGeneratorLayersPtr &intermediate_layers, coord_t line_width, bool sparse, bool own_filament,
    const std::function<void()> &beside = {});

// Take what the fill prints nothing of, an island or an arm of a roof narrower than a line, out of roof_layers, the
// roof layers of each layer, and of roofs, their polygons, where the hollow body of the layer prints in its place: the
// inner trees keep out of the roofs of their layer and take them for material, so the roof above, often a little wider
// there, would stand on nothing. A bottom interface stays, but for one in a base interface, which prints as the body
// does, and so does a contact if own_filament, as the base would stick to the model in its place. roof_lines: the roofs
// print lines, not loops. The rest is as for organic_widen_bodies_under_roofs(). Returns for each layer what it took
// out of the contacts, right under the model.
std::vector<Polygons> organic_leave_out_silent_roofs(const SupportGeneratorLayersPtr &bodies,
    const std::vector<SupportGeneratorLayersPtr> &roof_layers, std::vector<Polygons> &roofs, coord_t line_width,
    coord_t roof_line_width, coord_t layer_height, coord_t roof_loop_clip, bool roof_lines, bool own_filament);

// Give the parts of the dense base interfaces narrower than six lines to the hollow bodies: the filament of the base
// prints both, and the lines of an interface as narrow would break the walls round it into dashes. The walls run on
// through them, and what they leave is filled, see SupportGeneratorLayer::narrow_interface. base_interfaces holds the
// base interface of the layer of each body, or null, and roofs and, if not empty, base_roofs the roofs and the base
// interfaces of each layer, which lose these parts too. Where one reaches a line or more past the bodies and roofs of
// the layer below, onto the model too, it stays, as its lines bridge from body to body. The layer on the bed and those
// up to raft_top, the top of the raft, keep theirs: the raft is laid under its interfaces, see generate_raft_base(),
// and prints them.
void organic_take_narrow_base_interfaces(const SupportGeneratorLayersPtr &bodies,
    const SupportGeneratorLayersPtr &base_interfaces, std::vector<Polygons> &roofs, std::vector<Polygons> &base_roofs,
    coord_t line_width, coordf_t raft_top = 0.);

// Fill the holes and the slits of the branch bodies where the body of the layer above covers them, with
// everything inside, away from the model. bodies are sorted by print_z, model holds for each the model grown by the
// XY distance, together with the model of the layers within the Z distances above and below it. Unless the bodies are
// hollow, what of a hole is wider than four lines stays open. throw_on_cancel, if set, is called at each layer. after,
// if set, is called for the layers from the top down in turn, once nothing here reads or changes them any more: not for
// the two lowest ones. It runs beside the filling and may change the bodies of the layers it was called for. before, if
// set, is called once ahead of that, beside what reads the bodies only.
void organic_fill_covered_holes(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &model,
    coord_t line_width, bool hollow, const std::function<void()> &throw_on_cancel = {},
    const std::function<void()> &before = {}, const std::function<void(size_t)> &after = {});

// The first layer on the bed keeps gap from first_model, the model of its layer, see generate_raft_base(). The bodies
// of the first layer are cut by it, and going up, the bodies and the roofs of the layers above keep within rate of the
// support of the layer below over it, but for its parts narrower than a line, so that each stands on the one below,
// until that reach has crossed it. A branch out of that reach is kept down to its foot, which is set as feet_in_gap of
// the first body layer. bodies hold a layer each and may hold nullptr, roof_layers the roof layers of each, and roofs
// their polygons, kept in step. What the fill prints nothing of the roofs on the bed holds nothing over it; rims are
// the parts of roofs on the bed the flange prints, which hold as the roofs do, see organic_bed_roofs_printed(). The
// rest is as for organic_leave_out_silent_roofs(). Returns the gap round first_model but for those feet.
Polygons organic_keep_off_first_layer_gap(SupportGeneratorLayersPtr &bodies,
    const std::vector<SupportGeneratorLayersPtr> &roof_layers, std::vector<Polygons> &roofs, const Polygons &rims,
    const Polygons &first_model, coord_t gap, coord_t line_width, coord_t rate, coord_t roof_line_width,
    coord_t layer_height, coord_t roof_loop_clip, bool roof_lines);

// What organic_keep_merged_bodies_whole() below keeps of the bodies, found going down a layer after another, so that it
// may follow organic_fill_covered_holes(), which goes down as well.
class OrganicWholeBodies
{
public:
    // bodies are to outlive this, and their layers change as it goes down. The rest is as told below.
    OrganicWholeBodies(const SupportGeneratorLayersPtr &bodies, coord_t move, coord_t line_width,
        const std::function<void()> &throw_on_cancel = {});

    // Makes the model ready to go down. With first_model it goes ahead of organic_keep_off_first_layer_gap(), told by
    // the same first_model, gap and rate, which leaves the layers above those it cuts as they are: the model of the
    // first layer gets the whole gap round first_model, as it most often does there.
    void start(const std::vector<Polygons> &model, const Polygons &first_model = {}, coord_t gap = 0,
        coord_t rate = 0);
    // Goes on down to layer_idx, or to the lowest one the gap leaves as it is, changing the layers down to that and
    // reading none below it.
    void go_down_to(size_t layer_idx);
    // Goes on down over all the layers. If the first one of model is not as it was told at the start, or there was no
    // start, it goes from the top again, with the bodies put back as they were.
    void finish(const std::vector<Polygons> &model);

    // Of each layer what it adds and the bodies it was added to.
    std::vector<Polygons> added, trunks_of;
    // The lowest layer of bodies, once it is finished.
    size_t                lowest = 0;

private:
    // The islands of a layer with their boxes.
    struct Islands
    {
        std::vector<Polygons>    shapes;
        std::vector<BoundingBox> boxes;
    };

    void keep_whole(size_t layer_idx);

    const SupportGeneratorLayersPtr &m_bodies;
    const coord_t                    m_move, m_line_width;
    const std::function<void()>      m_throw_on_cancel;
    // The model of each layer and of those below it.
    std::vector<Polygons>            m_model_below;
    // The bodies kept whole on the last layer, which go on down narrowing whatever the bodies below them do.
    Polygons                         m_whole;
    // The islands of the last layer, if nothing was added to it.
    std::optional<Islands>           m_known;
    // The last layer gone down to, at first the top one, and the one it goes down to ahead of the first layer gap.
    size_t                           m_reached = 0, m_waiting = 0;
};

// How far organic_limit_hollow_bodies() narrows a body kept whole a layer: by move, or half a line_width where that is
// less.
inline coord_t organic_whole_move(const coord_t move, const coord_t line_width)
{
    return std::min(move, line_width / 2);
}

// Keep a body whole where it splits going down into the branches that merge into it going up, narrowing by move a layer
// into them, away from the model on the layer and below it, but its end in the air between them where it comes apart
// from them. bodies hold a layer each and may hold nullptr; model holds for each layer the model with the gaps around
// it. Where the body stands out of a trunk it touches, a strip of it narrower than two lines of line_width, which the
// walls do not go round, is not kept, though a corner of 39 degrees or more may be, its point narrower, see
// organic_whole_added(). Going up, what is kept grows by move a layer out of what the walls go round.
// first_layer_expansion is how far the first layer grows on the bed, see generate_raft_base(), which holds an end as
// it grows. throw_on_cancel, if set, is called at each layer.
void organic_keep_merged_bodies_whole(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &model,
    coord_t move, coord_t line_width, coord_t first_layer_expansion,
    const std::function<void()> &throw_on_cancel = {});

// Keep each body that stands on the layer below within half a line_width, or move where that is more, of what it stands
// on there going up: the body below but its parts narrower than line_width, the roofs, and the model where the support
// may rest on it, on_model: model_under of that layer where it is set, see organic_model_under(), else its model. Where
// it may not, over the model of any layer below within move, or within lean of the layer, if set, where that is more:
// how far the branches lean from it to the layer below, see TreeSupportSettings::branch_lean(). That is no farther than
// elsewhere. A body standing on none of them is left as it is, but where the support may not rest on the model, a part
// over the model of a layer below touching neither the layer below nor its roofs is dropped with all that stands on it
// alone, unless that holds a roof of its own or the model over it, or goes on up past the layers of bodies. A body over
// such a part and a strip of the layer below reaches from the strip where it prints a bead, half a line wide at least,
// in a hollow body only. In a hollow body standing on the layer below, a crack narrower than line_width, most of it
// within half of it of what the limit cuts off and over what the layer below prints, is closed, off the model and the
// roofs of the layer, and so is a crack going up that overlaps one closed on the layer below, cut or not. Only a crack
// with a part printing a bead on one side of it alone is closed, see organic_close_cracks(). bodies, roofs and model
// hold their layers as for organic_widen_bodies_under_roofs().
// model_near holds them as model does, with the least gap the branches keep from it, which tells a ledge over a part
// from the wall below it; empty, model does. throw_on_cancel, if set, is called at each layer. before, if set, is
// called for each layer from 1 up in turn, to make its body ready, reading no body but it and the one below, and after
// for layers from 1 up in turn, once nothing here reads or changes them any more: not for the last ones. Both run
// beside the limit.
void organic_limit_body_growth(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, bool on_model, coord_t line_width, coord_t move, bool hollow = true,
    const std::vector<Polygons> &model_near = {}, const std::function<void()> &throw_on_cancel = {},
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under = {},
    const std::function<void(size_t)> &before = {}, const std::function<void(size_t)> &after = {},
    const std::function<coord_t(size_t)> &lean = {});

// Keep each hollow body that goes on over a body of the layer below whole there but for a band of step along its outline,
// away from the model and the roofs of its own layer. A body ending with an inside, wider than one and a half lines of
// line_width, goes on as well, narrowing by step a layer until its walls meet. bodies, roofs and model hold their layers
// as for organic_widen_bodies_under_roofs(). throw_on_cancel, if set, is called at each layer.
void organic_limit_body_shrink(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, coord_t step, coord_t line_width,
    const std::function<void()> &throw_on_cancel = {});

// The three above on hollow bodies in turn: kept whole by organic_whole_move(), limited in growth, by lean as well, and
// limited in shrinking by step. Going up, each follows a few layers after the one before it, side by side. whole, if
// set, holds what is kept whole of these bodies as far down as it was found already.
void organic_limit_hollow_bodies(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, bool on_model, coord_t line_width, coord_t move, coord_t step,
    coord_t first_layer_expansion, const std::vector<Polygons> &model_near = {},
    const std::function<void()> &throw_on_cancel = {},
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under = {}, OrganicWholeBodies *whole = nullptr,
    const std::function<coord_t(size_t)> &lean = {});

// Whether layers of layer_height are fine for walls of line_width: lower than a sixth of a line, where a wall over the
// wall below by half a line leans out over nothing by far more than 45 degrees, 80 degrees at 0.02 mm layers and
// 0.22 mm lines.
inline bool organic_fine_layers(const coord_t layer_height, const coord_t line_width)
{
    return 6 * layer_height < line_width;
}

// How far a hollow body narrows a layer at most, see organic_limit_body_shrink(): half a line_width, or at fine layers,
// see organic_fine_layers(), a layer_height, 45 degrees; and never less than move, the branch angle.
inline coord_t organic_wall_step(const coord_t layer_height, const coord_t line_width, const coord_t move)
{
    return std::max(move, organic_fine_layers(layer_height, line_width) ? layer_height : line_width / 2);
}

// Under each top of a hollow body standing farther than step from what it stands on below, as
// organic_limit_body_growth() leaves a body growing by half a line a layer, add a wedge going down from it narrower by
// step a layer, until it lies within step of the body below, so that the walls lean out by step a layer at most going
// up. A part of a top over a hole of what it stands on is left, as is a top standing on nothing, and the wedges keep
// out of the model, the roofs and, where the support may not rest on the model (on_model false), the model of any
// layer below; and a line and a half away from the bodies below a top does not stand on. A wedge is kept going up only
// where it stands within step of what lies below it, a diagonal of step at a corner, so that over where its foot is
// cut off it grows back by step a layer. Nothing is done where step is half a line_width or more. bodies, roofs and
// model hold their layers as for organic_widen_bodies_under_roofs(); only the polygons of the bodies change.
// throw_on_cancel, if set, is called at each layer. model_under, if set, gives the model a body of the layer above a
// given one stands on, see organic_model_under(), which a wedge going up stands on in place of the model of that layer
// where the support rests on the model.
void organic_reach_tops(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, bool on_model, coord_t line_width, coord_t step,
    const std::function<void()> &throw_on_cancel = {},
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under = {});

// Whether widening by delta keeps the cut of an island as it is but for the points it drops, see offset_input(): a
// point closer than a fraction of delta to the last one it keeps, which moves the widened outline less than that. With
// them, though, it may drop a contour it keeps fewer than three points of, turn one it keeps winding the other way
// round, or twist one where an edge it joins past them crosses or touches another, as of a sharp tip of the island
// that the cut leaves little of, though the island widened covers it. Where it drops, turns or twists a hole, the
// widening covers that all the same.
bool organic_widens_cut_as_it_is(const Polygons &cut, float delta);

// The part of an island of the slices clipped to box, see ClipperUtils::clip_clipper_polygons_with_subject_bbox(),
// widened round by delta: within box shrunk by delta, the island widened, but for the points the widening drops, see
// offset_input(). The clip keeps the far corners of the island and joins them outside box, where the contour may wind
// the other way, so it is cut to box exactly before it is widened, or, where the widening would not keep the cut as it
// is, see organic_widens_cut_as_it_is(), cut by a box a little larger, a few times, and last larger by delta, reaching
// out that much farther. None where the island is to be widened whole: where the part lies within box, as it is all of
// the island, where a larger box takes in extents, those of the contour of the island as Layer::lslices_bboxes holds
// them, or where the widening keeps none of the cuts as they are. points, if set, is set to the points of the cut
// widened where the last box, larger by delta, cuts it, else nought.
std::optional<Polygons> organic_widen_part(const ExPolygon &island, const BoundingBox &extents, const Polygons &part,
    const BoundingBox &box, float delta, size_t *points = nullptr);

// What organic_model_under() finds the model from, kept from call to call: of one object and its settings, while its
// slices stay as they are. Once resized for all its layers, it may be asked from several threads, but for one layer
// from one at a time. It takes up as much as it keeps until let go.
struct OrganicModelUnderCache
{
    // The model under all the areas a branch of a layer may rest on, found once finding it near the boxes asked for has
    // gone through as many points as finding it all at once does, or near a box half as many; those points, counted
    // once and then for the islands cut farther out, see organic_model_under(), and the points finding it near the
    // boxes went through.
    struct Whole
    {
        bool     found = false;
        Polygons model;
        size_t   points = 0;
        size_t   spent  = 0;
    };
    // By layer of the support.
    std::vector<Whole>                 layers;
    // The islands of the slices widened round by the XY distance, by layer of the object and island, once a box takes
    // in half the points of one or more, the part of one near a box is not widened as it is cut, see
    // organic_widen_part(), or the cut of one by a box as much larger as the XY distance takes in half its points or
    // more, where widening it whole keeps it as it is, until the model under all the areas of that layer is found. A
    // sliver an island of a few points widened whole drops all of, see offset_input(), is no footing then, though
    // widened as cut it may be: a strip a few um across; a body standing on it alone then widens as one standing on
    // none, see organic_widen_bodies_under_roofs(). And whether the points of an island as much farther out than the
    // box around all the areas as the XY distance count in what finding the model under all of them goes through, once
    // a cut of it that much larger than a box asked for was widened as it is, which they keep counting where the island
    // is widened whole later; and whether widening it whole was found not to keep it as it is.
    std::vector<std::vector<Polygons>> islands;
    std::vector<std::vector<bool>>     island_known;
    std::vector<std::vector<bool>>     island_far_counted;
    std::vector<std::vector<bool>>     island_whole_drops;

    void resize(size_t support_layers, size_t object_layers)
    {
        layers.resize(support_layers);
        islands.resize(object_layers);
        island_known.resize(object_layers);
        island_far_counted.resize(object_layers);
        island_whole_drops.resize(object_layers);
    }
};

// The model a body on the layer above layer_idx stands on where the support may rest on it, within box: the areas a
// branch of that layer may rest on, see TreeModelVolumes::getPlaceableAreas(), the top of the model of object a bottom
// Z distance below widened by the least XY distance but for the slice of that layer widened by it and the support
// blockers, and widened to the XY distance, which a foot dropped beside a slope keeps from the model, but no farther
// from that top than the XY distance all round. That reaches as far into the gap of the slice and the blockers, where
// no body lies. The collision of a layer is no material to stand on: it holds the gaps around the model, the model
// within the Z distances above and below and the support blockers.
// cache keeps what the model is found from, from call to call; what is found differs with it and without outside box,
// and by rounding within it, but for a sliver an island widened whole drops all of, see OrganicModelUnderCache.
Polygons organic_model_under(const PrintObject &object, const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, size_t layer_idx, const BoundingBox &box,
    OrganicModelUnderCache *cache = nullptr);

// The model under contact, the bottom contact of layer_idx, within box. A bottom contact takes the place of the body on
// its layer and is not printed, see generate_support_toolpaths(), so that what lies on the layer above rests on the
// model the contact lies on, a layer farther down than organic_model_under() looks for it. A contact may run past the
// model, where nothing is under it.
Polygons organic_model_under_contact(const PrintObject &object, const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, size_t layer_idx, const BoundingBox &box, const Polygons &contact,
    OrganicModelUnderCache *cache = nullptr);

// Widen the top layers of the bodies under the lowest layer of a roof, where the roof hangs over the material below it,
// by move a layer going up, half a line at most, until it does not, keeping the bodies a line and a half apart but the
// flares of tips and near where the roof still hangs; where move is less than a 128th of the widest, two and a half
// lines, in stairs of that 128th, so in no more than 128 steps, and where it is no more than SCALED_EPSILON, not at
// all. The layers below the top one take, of the tips and of the bodies that widen, only what lies near the roof, no
// farther from it than a body may grow over the layers of a flare, so that a body growing going up does not widen them
// elsewhere. With limit_growth, what a layer adds lies within half a line, or move where that is more, of what its body
// stands on below: the bodies of that layer as widened, the roofs, and model_under of that layer, what lies under the
// layer above it but support: the model, see organic_model_under() and organic_model_under_contact(), and the raft.
// That holds a roof as well: under a bottom interface the bodies widen only where it runs past the model. A body
// standing on none of them, or with no layer right below it, widens as it is; a piece of a body narrower than half a
// line, or than a line in a filled base, hollow false, which prints nothing, is no such body, nor is a body standing on
// such pieces only, and it holds up nothing, nor does such a piece of the flare below. Where the flare unclipped would
// hold the roof but it then hangs, the bodies widen by a step more, reaching as many layers lower down as the step
// holds moves, up to the widest, keeping the flare that leaves the least of it hanging. The roof hangs where a line of
// it in the directions roof_angles, see SupportParameters::support_interface_angle(), or with none, a loop of it along
// its outline, runs farther from that material than a line between two lines of the base, or along a gap in it narrower
// than that, or than half a line where it ends in the air; where a loop off that material bends away from the line
// between the ends of a stretch of it by more than a line, the stretch then longer than two lines; and a part of it too
// narrow for a loop that a loop the fill prints through it, along its middle and on into the rest of the roof, passes
// over, where a point of it lies farther than reach from that material, or where that loop hangs. Where base_roofs hold
// the parts of the roofs of a layer that a base interface prints, those print lines in the directions base_angles, see
// organic_base_roof_angles(), and the loops of the rest run along its outline.
// bodies hold a layer each, up to the layer above the top body, and may hold nullptr; roofs and model hold for each
// layer the roofs printed on it and the model with the gaps around it. The widened tips, and the bands the wider bodies
// widen by, are added to the solid polygons of their layers. throw_on_cancel, if set, is called at each roof, step and
// layer a flare is tried on. first_layer_expansion is how far the first layer of the support grows on the bed, see
// generate_raft_base(), which a piece of it prints with, in lines first_layer_width wide, or line_width if that is 0.
// layer_height is the layer height the fill spaces the loops of a roof for, or if 0 the height of the layer under it,
// roof_loop_clip what the fill clips off the end of a loop, see organic_roof_loop_clip(), and roof_line_width the
// width of the lines of a roof, which it spaces them for too, or line_width if that is 0. Nothing of what of a roof the
// fill prints nothing of, an island none of whose loops it prints or a part too narrow for a loop that no loop it
// prints passes over, is held, and it holds up nothing of the roof above it.
void organic_widen_bodies_under_roofs(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const std::function<Polygons(size_t, const BoundingBox &)> &model_under,
    bool limit_growth, coord_t line_width, coord_t tip_radius, coord_t move, coord_t reach,
    const std::vector<double> &roof_angles = {}, const std::function<void()> &throw_on_cancel = {},
    const std::vector<Polygons> &base_roofs = {}, const std::vector<double> &base_angles = {},
    coord_t first_layer_expansion = 0, coord_t first_layer_width = 0, coord_t layer_height = 0,
    coord_t roof_loop_clip = 0, coord_t roof_line_width = 0, bool hollow = true);

// End the hollow bodies at the sparse roofs of their layer where the layer above needs nothing of what reaches past
// them: the wall of a body printed there would run beside the outline of the roof, as an arc along it, half over
// nothing. The far side of a flare reaches past a roof so, as a flare widens a body all around, see
// organic_widen_bodies_under_roofs(), and so does a body between two roofs. What lies within a line of where the body
// above goes on past the roof, or of where the roof above reaches out too far for its outline to lie on this one,
// stays, and so does what lies as close to in_contacts: for each layer where its body prints in the place of a contact,
// right under the model, see organic_leave_out_silent_roofs(). If own_filament, the roofs print with another filament
// than the bodies and hold none of them. bodies hold a layer each and may hold nullptr; roofs hold for each layer the
// roofs printed on it. The first layer on the bed is a flange and stays. throw_on_cancel, if set, is called at each
// layer with roofs.
void organic_end_bodies_at_sparse_roofs(const SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &in_contacts, coord_t line_width, bool own_filament,
    const std::function<void()> &throw_on_cancel = {});

// Cut the base interface on the bed by the interface and the contact there, of which either may be nullptr: where they
// overlap, the interface material prints. What that leaves of the base interface narrower than a line would print
// nothing, and the roof over it would lie on nothing: beside the interface it prints with it.
void organic_cut_base_interface_on_bed(SupportGeneratorLayer &base, SupportGeneratorLayer *interface,
    const SupportGeneratorLayer *contact, coord_t line_width);

// Grow trees inside the hollow bodies under what the layer above prints over their inside, roofs, walls and parts
// printed solid: tips as many as it takes to hold every line or loop of a roof, see organic_roof_angles(), and to bring
// every point of a roof that prints, or that a roof of the layer above lies within reach of, within reach of what holds
// it, see below, of a wall within a line and of a solid part within half a line, and below them trees that lean by the
// branch angle toward the nearest wall until they stand on it, if they reach it before the bed, and otherwise go
// straight down, merging by the preferred angle. bodies, roofs and model hold their layers as for
// organic_widen_bodies_under_roofs(). The trees inside a body are added to the inner trees of their layers, those that
// leave it below to the polygons. On the first layer inner_trees holds the feet of the trees coming down onto it and
// lone_feet those of the tips grown on it, which start no tree, printed separately from a sparse flange where its
// lines, with the interfaces the layer prints beside it, would not hold what they hold, see organic_fill_first_layer().
// first_layer_width is the width of the lines of the first layer.
// The directions of the lines of the lowest roof layers: an interlaced pattern turns them from layer to layer, and the
// contact layer of a grid crosses them; a roof printed in loops, concentric or as a spiral, has none, nor does one of
// the default pattern right under the model, which prints loops there.
std::vector<double> organic_roof_angles(const PrintObject &object, const SupportParameters &params);
// What the fill clips off the end of the last loop of a roof printed in loops: for a Spiral Inset half the distance
// between its loops, the least it clips, see FillSpiralInset, which clips more where the loop turns by 45 to 120
// degrees at its seam, so that the trees hold a little more of such a loop than prints; nothing for concentric loops.
coord_t organic_roof_loop_clip(const SupportParameters &params);
// The directions of the lines of a base interface under a roof printed in loops, where the support prints one: it
// prints lines in the direction of the interface whatever the pattern. None where the roof prints lines, as a base
// interface under it does too, or where the support prints no base interface.
std::vector<double> organic_base_roof_angles(const PrintObject &object, const SupportParameters &params);

// roof_angles are the directions of the lines of the lowest roof layers, see organic_roof_angles():
// the trees hold every one of those lines where the fill lays them, half its spacing in from the outline of the roof at
// least, probed a quarter of a line apart, but for a stretch nearer the outline than half the spacing less half that
// pitch; with none, every loop of a roof printed in loops along its outline, and those the fill prints through a part
// too narrow for one, along its middle and on into the rest of the roof. Every point of a roof lies within reach of
// them as well, but what of a roof printed in loops the fill prints nothing of, as where the bodies widen, see
// organic_widen_bodies_under_roofs(), where no roof of the layer above lies within reach of it: it holds that roof, as
// the trees keep out of the roofs of their layer. base_roofs and base_angles are as for
// organic_widen_bodies_under_roofs(). model_near is, by layer, the model with the least XY distance, which the trees
// keep out of where their body lies, as it did, and model_whole the one with the whole distance, which they keep out of
// beside it and in its holes. If the support may rest on the model, a tree may rest on it within the least distance.
// Without model_near, the trees keep the whole distance everywhere, and if they may rest on the model, they widen over
// the top of it as they like. first_layer_gap is the gap of the first layer on the bed, which model_whole holds as
// well: the trees keep out of it in their bodies too, and none rests on it, as nothing prints there.
// support_blockers, by layer from the first, are the support blockers, which model_near holds as well and no tree rests
// on. roof_loop_clip is what the fill clips off the end of a loop of a roof, see organic_roof_loop_clip(), and
// roof_line_width the width of the lines of a roof, which the fill spaces its lines and loops for, or the support line
// width if that is 0.
void organic_grow_trees_inside_hollow_bodies(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model_whole, const TreeSupportSettings &config, coord_t reach,
    coord_t first_layer_width, const std::vector<double> &roof_angles = {},
    const std::function<void()> &throw_on_cancel = {},
    const std::vector<Polygons> &base_roofs = {}, const std::vector<double> &base_angles = {},
    const std::vector<Polygons> &model_near = {}, coord_t roof_loop_clip = 0, coord_t roof_line_width = 0,
    const std::vector<Polygons> &support_blockers = {}, const Polygons &first_layer_gap = {});

// Points on each of the input lines, the tips of trees along an overhang, distance apart at most and at least that far
// from each other, both ends of a line among them; at least min_points of them, closer if need be. A short line gets
// one in its middle.
[[nodiscard]] Polylines ensure_maximum_distance_polyline(const Polylines &input, double distance, size_t min_points);

// Tips of tip_radius supporting an area interface, connect_length apart but no closer than their diameter and a line:
// on the outline of the area inset by half a line, one at every sharp convex corner and evenly between the corners;
// inside, on a hexagonal lattice fixed in the object's coordinates, at least half the spacing from the outline; and one
// wherever a point of the area is still farther than 0.7 spacing, and than the least distance, from them all. Two points
// of the outline closer than the least distance share one tip in their middle, so a strip too narrow for two rows of
// tips gets one along its middle. An area whose inset outline lies within two lines of the disc of one tip in its middle
// gets only that tip.
Polylines organic_roof_tips(const Polygons &area, coord_t line_width, coord_t tip_radius, coord_t connect_length);

// Organic specific: Smooth branches and produce one cummulative mesh to be sliced.
void organic_draw_branches(
    PrintObject                     &print_object,
    TreeModelVolumes                &volumes, 
    const TreeSupportSettings       &config,
    std::vector<SupportElements>    &move_bounds,

    // I/O:
    SupportGeneratorLayersPtr       &bottom_contacts,
    SupportGeneratorLayersPtr       &top_contacts,
    InterfacePlacer                 &interface_placer,

    // Output:
    SupportGeneratorLayersPtr       &intermediate_layers,
    SupportGeneratorLayerStorage    &layer_storage,

    std::function<void()> throw_on_cancel);

} // namespace TreeSupport3D

void generate_tree_support_3D(PrintObject &print_object, TreeSupport* tree_support, std::function<void()> throw_on_cancel = []{});

} // namespace Slic3r

#endif /* slic3r_TreeSupport_hpp */
