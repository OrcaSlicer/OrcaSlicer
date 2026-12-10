#ifndef TREESUPPORT_BS_H
#define TREESUPPORT_BS_H

#include <cstddef>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <forward_list>
#include <list>
#include <memory>
#include <functional>
#include <unordered_map>
#include <map>
#include <math.h>
#include <unordered_set>
#include "libslic3r.h"
#include <vector>
#include "Polygon.hpp"
#include <utility>
#include "Support/SupportParameters.hpp"
#include "Support/TreeSupportCommon.hpp"
#include "tbb/concurrent_unordered_map.h"
#include "../ExPolygon.hpp"
#include "../Point.hpp"
#include "../Slicing.hpp"
#include "../MinimumSpanningTree.hpp"
#include "../Flow.hpp"
#include "../PrintConfig.hpp"
#include "../SupportMergePlan.hpp"
#include "../Fill/Lightning/Generator.hpp"
#include "TreeModelVolumes.hpp"
#include "TreeSupport3D.hpp"
#include "SupportParametersBS.hpp"

#ifndef SQ
#define SQ(x) ((x)*(x))
#endif

namespace Slic3r
{
class PrintObject;
class SupportLayer;
// Bambu Studio 2.9.2 classic tree support generator, used for rack printers (P3C) only.
namespace BS
{
class TreeSupport;

struct LayerHeightData
{
    coordf_t print_z       = 0;
    coordf_t height        = 0;
    size_t   obj_layer_nr  = 0;
    LayerHeightData()      = default;
    LayerHeightData(coordf_t z, coordf_t h, size_t obj_layer) : print_z(z), height(h), obj_layer_nr(obj_layer) {}
    coordf_t bottom_z() {
        return print_z - height;
    }
};

// Z overrides X/Y 渐变间距合并：< 0 表示完整间距（最大），只在非负值中取最小。
inline coordf_t min_ramp_xy_gap(coordf_t a, coordf_t b)
{
    return a < 0. ? b : b < 0. ? a : std::min(a, b);
}

enum TreeNodeType {
    eCircle,
    eSquare,
    ePolygon
};


/*!
 * \brief Represents the metadata of a node in the tree.
 */
struct SupportNode
{
    static constexpr SupportNode* NO_PARENT = nullptr;

    SupportNode()
        : distance_to_top(0)
        , position(Point(0, 0))
        , orig_pos(Point(0, 0))
        , obj_layer_nr(0)
        , support_roof_layers_below(0)
        , to_buildplate(true)
        , parent(nullptr)
        , print_z(0.0)
        , height(0.0)
    {}

    // when dist_mm_to_top_==0, new node's dist_mm_to_top=parent->dist_mm_to_top + parent->height;
    SupportNode(const Point position, const int distance_to_top, const int obj_layer_nr, const int support_roof_layers_below, const bool to_buildplate, SupportNode* parent,
        coordf_t     print_z_, coordf_t height_, coordf_t dist_mm_to_top_ = 0, coordf_t radius_ = 0)
        : distance_to_top(distance_to_top)
        , position(position)
        , orig_pos(position)
        , obj_layer_nr(obj_layer_nr)
        , support_roof_layers_below(support_roof_layers_below)
        , to_buildplate(to_buildplate)
        , parent(parent)
        , print_z(print_z_)
        , height(height_)
        , dist_mm_to_top(dist_mm_to_top_)
        , radius(radius_)
    {
        if (parent) {
            parents.push_back(parent);
            type = parent->type;
            overhang = parent->overhang;
            orig_pos = parent->orig_pos;
            carried_mass = parent->carried_mass;
            if (dist_mm_to_top == 0)
                dist_mm_to_top = parent->dist_mm_to_top + parent->height;
            if (radius == 0 && parent->radius>0)
                radius = parent->radius + (dist_mm_to_top - parent->dist_mm_to_top) * diameter_angle_scale_factor;
            parent->child = this;
            for (auto& neighbor : parent->merged_neighbours) {
                neighbor->child = this;
                parents.push_back(neighbor);
                carried_mass += neighbor->carried_mass;
            }
            is_sharp_tail = parent->is_sharp_tail;
            skin_direction = parent->skin_direction;
        }
    }

#ifdef DEBUG // Clear the delete node's data so if there's invalid access after, we may get a clue by inspecting that node.
    ~SupportNode()
    {
        parent = nullptr;
        merged_neighbours.clear();
    }
#endif // DEBUG

    /*!
     * \brief The number of layers to go to the top of this branch.
     * Negative value means it's a virtual node between support and overhang, which doesn't need to be extruded.
     */
    int distance_to_top;
    coordf_t dist_mm_to_top = 0;  // dist to bottom contact in mm

    // all nodes will have same diameter_angle_scale_factor because it's defined by user
    static double diameter_angle_scale_factor;

    /*!
     * \brief The position of this node on the layer.
     */
    Point          position;
    Point          movement; // movement towards neighbor center or outline
    Point          orig_pos;
    mutable double radius          = 0.0;
    mutable double max_move_dist   = 0.0;
    TreeNodeType   type            = eCircle;
    bool           is_corner       = false;
    bool           is_processed    = false;
    bool           need_extra_wall = false;
    bool           is_sharp_tail   = false;
    bool           valid = true;
    float          carried_mass = 0.0;  // Virtual carried mass (supported overhang area) used to prioritize light-to-heavy branch merging
    // Z overrides X/Y 渐变：本节点裁剪用的 XY 间距，< 0 表示用 support_object_xy_distance。
    // 由 generate_contact_points() / drop_nodes() 显式写入。
    coordf_t       xy_gap       = -1.;

    float total_carried_mass() const
    {
        float mass = carried_mass;
        for (const SupportNode *neighbor : merged_neighbours)
            mass += neighbor->carried_mass;
        return mass;
    }

    // BBS multi-diameter: set by fold_nodes_multi_diameter(). A coarse nozzle prints several node layers as
    // one slab, so the chain is folded onto that grid before any area exists. slab_height > 0 marks a node
    // that carries a whole slab: its disk is one extrusion spanning [print_z - slab_height, print_z] and has
    // to clear the object over that entire span, not only at its own layer.
    coordf_t       slab_height { 0. };
    // Lowest object layer the slab covers, for the span collision lookup.
    size_t         slab_bottom_obj_layer { 0 };
    // Position of this node on the folded grid, counted from the bed. Drives the interface pattern
    // alternation that used to be derived from the object layer number.
    int            slab_index { -1 };
    // BBS multi-diameter: wall line width of this base node when it sits next to a nozzle change, set by
    // smooth_line_width_multi_diameter(). 0 keeps the layer's default support line width.
    coordf_t       line_width { 0. };
    bool           fading          = false;
    double         overhang_degree = 0.0;  // overhang degree for cooling just like perimeter
    ExPolygon      overhang; // when type==ePolygon, set this value to get original overhang area
    // Set once a polygon node reaches distance_to_top == 0 and handed to its children. The nodes above that
    // are compared against it before, so it needs a value: left uninitialized, the comparison follows whatever
    // the heap held, and two slices of one job could grow different trees.
    coordf_t       origin_area = 0.;
    coordf_t       target_radius = -1.;

    /*!
     * \brief The direction of the skin lines above the tip of the branch.
     *
     * This determines in which direction we should reduce the width of the
     * branch.
     */
    Point skin_direction;

    /*!
     * \brief The number of support roof layers below this one.
     *
     * When a contact point is created, it is determined whether the mesh
     * needs to be supported with support roof or not, since that is a
     * per-mesh setting. This is stored in this variable in order to track
     * how far we need to extend that support roof downwards.
     */
    int support_roof_layers_below;
    int obj_layer_nr;

    /*!
     * \brief Whether to try to go towards the build plate.
     *
     * If the node is inside the collision areas, it has no choice but to go
     * towards the model. If it is not inside the collision areas, it must
     * go towards the build plate to prevent a scar on the surface.
     */
    bool to_buildplate;

    /*!
     * \brief The originating node for this one, one layer higher.
     *
     * In order to prune branches that can't have any support (because they
     * can't be on the model and the path to the buildplate isn't clear),
     * the entire branch needs to be known.
     */
    SupportNode* parent;
    std::vector<SupportNode*> parents;
    SupportNode* child = nullptr;

    /*!
    * \brief All neighbours (on the same layer) that where merged into this node.
    *
    * In order to prune branches that can't have any support (because they
    * can't be on the model and the path to the buildplate isn't clear),
    * the entire branch needs to be known.
    */
    std::list<SupportNode*> merged_neighbours;

    coordf_t print_z;
    coordf_t height;

    bool operator==(const SupportNode& other) const
    {
        return position == other.position;
    }
};

// The 1e-5 mm coordinate grid of Bambu Studio, as seen from this object's coordinates.
struct BSGrid
{
    static constexpr double scaling_factor = 0.00001;
    // Scaled units per grid step.
    coord_t units = std::max<coord_t>(1, coord_t(std::llround(scaling_factor / SCALING_FACTOR)));
    // Bambu Studio truncates the object centre on its own grid: where its origin lies in this object's coordinates.
    Point   shift { 0, 0 };
};

/*!
 * \brief Lazily generates tree guidance volumes.
 *
 * \warning This class is not currently thread-safe and should not be accessed in OpenMP blocks
 */
class TreeSupportData
{
public:
    TreeSupportData() = default;
    /*!
     * \brief Construct the TreeSupportData object
     *
     * \param xy_distance The required clearance between the model and the
     * tree branches.
     * \param max_move The maximum allowable movement between nodes on
     * adjacent layers
     * \param radius_sample_resolution Sample size used to round requested node radii.
     * \param collision_resolution
     */
    TreeSupportData(const PrintObject& object, coordf_t radius_sample_resolution, coordf_t collision_resolution);
    ~TreeSupportData() {
        clear_nodes();
    }

    TreeSupportData(TreeSupportData&&) = delete;
    TreeSupportData& operator=(TreeSupportData&&) = delete;

    TreeSupportData(const TreeSupportData&) = delete;
    TreeSupportData& operator=(const TreeSupportData&) = delete;

    /*!
     * \brief Creates the areas that have to be avoided by the tree's branches.
     *
     * The result is a 2D area that would cause nodes of radius \p radius to
     * collide with the model.
     *
     * \param radius The radius of the node of interest
     * \param layer The layer of interest
     * \return Polygons object
     */
    const ExPolygons& get_collision(coordf_t radius, size_t layer_idx) const;

    /*!
     * \brief Creates the areas that have to be avoided by the tree's branches
     * in order to reach the build plate.
     *
     * The result is a 2D area that would cause nodes of radius \p radius to
     * collide with the model or be unable to reach the build platform.
     *
     * The input collision areas are inset by the maximum move distance and
     * propagated upwards.
     *
     * \param radius The radius of the node of interest
     * \param layer The layer of interest
     * \return Polygons object
     */
    const ExPolygons& get_avoidance(coordf_t radius, size_t layer_idx, int recursions=0) const;

    Polygons get_contours(size_t layer_nr) const;
    Polygons get_contours_with_holes(size_t layer_nr) const;

    SupportNode* create_node(const Point position, const int distance_to_top, const int obj_layer_nr, const int support_roof_layers_below, const bool to_buildplate, SupportNode* parent,
        coordf_t     print_z_, coordf_t height_, coordf_t dist_mm_to_top_ = 0, coordf_t radius_ = 0);
    BSGrid bs_grid;
    void clear_nodes();
    std::vector<LayerHeightData> layer_heights;

    std::vector<std::unique_ptr<SupportNode>> contact_nodes;
    // ExPolygon                  m_machine_border;

private:
    /*!
     * \brief Convenience typedef for the keys to the caches
     */
    struct RadiusLayerPair {
        coordf_t radius;
        size_t layer_nr;
        int recursions;

    };
    struct RadiusLayerPairEquality {
        constexpr bool operator()(const RadiusLayerPair& _Left, const RadiusLayerPair& _Right) const {
            return _Left.radius == _Right.radius && _Left.layer_nr == _Right.layer_nr;
        }
    };
    struct RadiusLayerPairHash {
        size_t operator()(const RadiusLayerPair& elem) const {
            return std::hash<coord_t>()(elem.radius) ^ std::hash<coord_t>()(elem.layer_nr * 7919);
        }
    };

    /*!
     * \brief Round \p radius upwards to a multiple of m_radius_sample_resolution
     *
     * \param radius The radius of the node of interest
     */
    coordf_t ceil_radius(coordf_t radius) const;

    /*!
     * \brief Calculate the collision areas at the radius and layer indicated
     * by \p key.
     *
     * \param key The radius and layer of the node of interest
     */
    const ExPolygons& calculate_collision(const RadiusLayerPair& key) const;

    /*!
     * \brief Calculate the avoidance areas at the radius and layer indicated
     * by \p key.
     *
     * \param key The radius and layer of the node of interest
     */
    const ExPolygons& calculate_avoidance(const RadiusLayerPair& key) const;

    tbb::spin_mutex  m_mutex;

public:
    bool is_slim = false;
    /*!
     * \brief The required clearance between the model and the tree branches
     */
    coordf_t m_xy_distance;

    double branch_scale_factor = 1.0; // tan(45 degrees)

    /*!
     * \brief Sample resolution for radius values.
     *
     * The radius will be rounded (upwards) to multiples of this value before
     * calculations are done when collision, avoidance and internal model
     * Polygons are requested.
     */
    coordf_t m_radius_sample_resolution;

    /*!
     * \brief Storage for layer outlines of the meshes.
     */
    std::vector<ExPolygons> m_layer_outlines;

    // union contours of all layers below
    std::vector<ExPolygons> m_layer_outlines_below;

    std::vector<double> m_max_move_distances;

    /*!
     * \brief Caches for the collision, avoidance and internal model polygons
     * at given radius and layer indices.
     *
     * These are mutable to allow modification from const function. This is
     * generally considered OK as the functions are still logically const
     * (ie there is no difference in behaviour for the user betweeen
     * calculating the values each time vs caching the results).
     *
     * coconut: previously stl::unordered_map is used which seems problematic with tbb::parallel_for.
     * So we change to tbb::concurrent_unordered_map
     */
    mutable tbb::concurrent_unordered_map<RadiusLayerPair, ExPolygons, RadiusLayerPairHash, RadiusLayerPairEquality> m_collision_cache;
    mutable tbb::concurrent_unordered_map<RadiusLayerPair, ExPolygons, RadiusLayerPairHash, RadiusLayerPairEquality> m_avoidance_cache;

    friend TreeSupport;
};

struct LineHash {
    size_t operator()(const Line& line) const {
        return (std::hash<coord_t>()(line.a(0)) ^ std::hash<coord_t>()(line.b(1))) * 102 +
            (std::hash<coord_t>()(line.a(1)) ^ std::hash<coord_t>()(line.b(0))) * 10222;
    }
};

/*!
 * \brief Generates a tree structure to support your models.
 */
class TreeSupport
{
public:
    /*!
     * \brief Creates an instance of the tree support generator.
     *
     * \param storage The data storage to get global settings from.
     */
    TreeSupport(PrintObject& object, const SlicingParameters &slicing_params);

    /*!
     * \brief Create the areas that need support.
     *
     * These areas are stored inside the given SliceDataStorage object.
     * \param storage The data storage where the mesh data is gotten from and
     * where the resulting support areas are stored.
     */
    void generate();

    void detect_overhangs(bool check_support_necessity = false);

    SupportNode* create_node(const Point  position,
        const int    distance_to_top,
        const int    obj_layer_nr,
        const int    support_roof_layers_below,
        const bool   to_buildplate,
        SupportNode* parent,
        coordf_t     print_z_,
        coordf_t     height_,
        coordf_t     dist_mm_to_top_ = 0,
        coordf_t     radius_ = 0)
    {
        return m_ts_data->create_node(position, distance_to_top, obj_layer_nr, support_roof_layers_below, to_buildplate, parent, print_z_, height_, dist_mm_to_top_, radius_);
    }

    int  avg_node_per_layer = 0;
    float nodes_angle = 0;
    bool  has_sharp_tails = false;
    bool  has_cantilever = false;
    double max_cantilever_dist = 0;
    SupportType support_type;

    std::unique_ptr<FillLightning::Generator> generator;
    std::unordered_map<double, size_t> printZ_to_lightninglayer;

    std::function<void()> throw_on_cancel;
    const PrintConfig* m_print_config;
    /*!
     * \brief Polygons representing the limits of the printable area of the
     * machine
     */
    ExPolygon m_machine_border;

    enum OverhangType : uint8_t { Normal = 0, SharpTail = 1, Cantilever = 1 << 1, Small = 1 << 2, BigFlat = 1 << 3, ThinPlate = 1 << 4, SharpTailLowesst = 1 << 5 };
    std::map<const ExPolygon*, OverhangType> overhang_types;
    std::vector<std::pair<Vec3f, Vec3f>>      m_vertical_enforcer_points;

private:
    coordf_t support_flare_step_width(coordf_t print_z, coordf_t layer_height) const;
    /*!
     * \brief Generator for model collision, avoidance and internal guide volumes
     *
     * Lazily computes volumes as needed.
     *  \warning This class is NOT currently thread-safe and should not be accessed in OpenMP blocks
     */
    std::vector<std::vector<SupportNode*>> contact_nodes;
    std::shared_ptr<TreeSupportData> m_ts_data;
    std::unique_ptr<TreeSupport3D::TreeModelVolumes> m_model_volumes;
    PrintObject    *m_object;
    const PrintObjectConfig* m_object_config;
    SlicingParameters        m_slicing_params;
    // Various precomputed support parameters to be shared with external functions.
    SupportParameters   m_support_params;
    // Parameters of the path generators shared with the other support generators (SupportCommon).
    Slic3r::SupportParameters m_path_params;
    SupportMergePlan    m_support_merge_plan;
    size_t          m_raft_layers = 0;  // number of raft layers, including raft base, raft interface, raft gap
    // Overhangs too close to the first object layer to grow a branch. With a raft they are merged into it instead.
    ExPolygons      m_raft_only_overhangs;
    size_t          m_highest_overhang_layer = 0;
    std::vector<std::vector<MinimumSpanningTree>> m_spanning_trees;
    std::vector< std::unordered_map<Line, bool, LineHash>> m_mst_line_x_layer_contour_caches;
    float    DO_NOT_MOVER_UNDER_MM = 2.0;
    coordf_t base_radius                        = 0.0;
    // Radius a branch starts with at the overhang, driven by tree_support_tip_diameter. Floored at
    // the support extrusion width so a thin tip cannot degenerate into a circle too small to extrude,
    // and capped by the branch radius, matching what the organic path does in TreeSupportCommon.
    coordf_t tip_radius                         = 0.4;
    const coordf_t MAX_BRANCH_RADIUS = 10.0;
    // Stepping granularity for the safe_offset_inc() collision walks, not a branch radius.
    const coordf_t MIN_BRANCH_RADIUS = 0.4;
    const coordf_t MAX_BRANCH_RADIUS_FIRST_LAYER = 12.0;
    const coordf_t MIN_BRANCH_RADIUS_FIRST_LAYER = 2.0;
    double diameter_angle_scale_factor = tan(5.0*M_PI/180.0);
    // minimum roof area (1 mm^2), area smaller than this value will not have interface
    const double minimum_roof_area{SQ(scaled<double>(1.))};
    // a base support area carried by less than this fraction of itself is treated as floating and dropped,
    // unless the support below carries a part of it as wide as the thinnest printable branch
    const double MIN_CARRIED_RATIO = 0.3;
    // An interface layer is drawn as the whole overhang and bridges across the branch tips under it, so the
    // fraction of itself it rests on is small by design and says nothing about whether it prints. Ask only
    // that it be anchored at all. Pruning a region also takes away what the regions above it stood on, so
    // holding an interface to the base threshold does not stay local: it takes the branch above it down too.
    // This concession is measured against the support below only; an interface resting on the model instead
    // has to clear MIN_CARRIED_RATIO, the same bar as a base standing on that ledge.
    const double MIN_CARRIED_RATIO_INTERFACE = 0.02;
    float        top_z_distance = 0.0;
    // BBS multi-diameter: the top gap follows the nozzle printing the overhang instead of support_top_z_distance.
    // Per object layer, the model outlines grouped by that gap, ascending. Empty when the gap is global: single
    // nozzle diameter, soluble interface (gap 0) or independent support layer heights.
    std::vector<std::vector<std::pair<float, ExPolygons>>> m_top_z_outlines;
    // The largest gap in m_top_z_outlines, top_z_distance when the gap is global.
    float m_top_z_max = 0.0;
    void  init_top_z_by_nozzle();
    // Largest gap of the material on an object layer.
    float top_z_at(size_t obj_layer_nr) const;
    // Gap under an overhang: the largest gap of the material it overlaps.
    float top_z_for_overhang(size_t obj_layer_nr, const ExPolygon &overhang) const;
    // Union into collision the outlines that lie within their own gap above obj_layer_nr.
    // clamp_to_first_layer_gap limits that XY expansion to support_object_first_layer_gap.
    // Sharp tails pass false and keep the top-z clearance.
    void  union_outlines_within_top_z(ExPolygons &collision, size_t obj_layer_nr, bool clamp_to_first_layer_gap = false) const;

    // Z overrides X/Y: contacts use the reduced XY gap, the branch body below ramps it back to
    // support_object_xy_distance one branch-angle step per layer. Off when the reduced gap is not smaller.
    // Contact gap is m_support_params.gap_xy, body gap is m_ts_data->m_xy_distance.
    bool     m_xy_ramp           = false;
    // Gap actually used for a node, as quantized for the caches below.
    coordf_t node_xy_gap(coordf_t gap) const;
    // A ramp node is clipped by its own gap when drawn. Sharp tails and the object first layer keep the old rules.
    // xy_gap >= 0 is only ever written while m_xy_ramp is on.
    bool is_ramp_node(const SupportNode &node, size_t obj_layer_nr) const
    {
        return obj_layer_nr > 0 && node.xy_gap >= 0. && ! node.is_sharp_tail &&
               node_xy_gap(node.xy_gap) < m_ts_data->m_xy_distance - EPSILON;
    }
    const ExPolygons &ramp_node_collision(const SupportNode &node, size_t obj_layer_nr) const
    {
        return ramp_draw_collision(obj_layer_nr, node_xy_gap(node.xy_gap));
    }
    // Per (object layer, gap) caches, keyed like TreeSupportData's collision cache.
    // ramp_collision() matches TreeSupportData::get_collision(0, layer) for drop_nodes();
    // ramp_draw_collision() matches draw_circles()'s base collision, including union_outlines_within_top_z().
    mutable tbb::concurrent_unordered_map<int64_t, ExPolygons> m_ramp_collision_cache;
    mutable tbb::concurrent_unordered_map<int64_t, ExPolygons> m_ramp_draw_collision_cache;
    const ExPolygons &ramp_collision(size_t obj_layer_nr, coordf_t gap) const;
    const ExPolygons &ramp_draw_collision(size_t obj_layer_nr, coordf_t gap) const;
    // Collision drop_nodes() uses for a node with this gap; the plain one when the ramp is off.
    const ExPolygons &node_collision(size_t obj_layer_nr, coordf_t gap);

    bool  is_strong = false;
    bool  is_slim                            = false;
    bool  with_infill                        = false;



    /*!
     * \brief Draws circles around each node of the tree into the final support.
     *
     * This also handles the areas that have to become support roof, support
     * bottom, the Z distances, etc.
     *
     * \param storage[in, out] The settings storage to get settings from and to
     * save the resulting support polygons to.
     * \param contact_nodes The nodes to draw as support.
     */
    void draw_circles();

    // Remove fine-grid interface and ordinary base material already occupied by a folded interface slab.
    // Runs after all typed areas are finalized and before later support passes read them back.
    void resolve_material_covered_by_folded_interfaces();

    /*!
     * \brief Removes support areas that nothing below them can carry.
     *
     * drop_nodes() may stop a branch without giving it a child (it ran into the model), and draw_circles()
     * paints such a node anyway, so its area can end up hanging in mid-air. Walking the layers bottom up and
     * dropping every region that is carried neither by the support underneath nor by the model catches those
     * leftovers regardless of which code path produced them. See GitHub #11681.
     *
     * How much of a region has to be carried depends on what it is: a base region stacks on the one below and
     * is held to MIN_CARRIED_RATIO, while an interface region bridges across the branch tips and only has to
     * be anchored at all, hence MIN_CARRIED_RATIO_INTERFACE.
     *
     * Not called. The draw_circles() call was removed because the carrier test
     * deletes bed-landing supports that still reach the plate and leaves them floating.
     */
    void prune_floating_supports();

    /*!
     * \brief Drops down the nodes of the tree support towards the build plate.
     *
     * This is where the cleverness of tree support comes in: The nodes stay on
     * their 2D layers but on the next layer they are slightly shifted. This
     * causes them to move towards each other as they are copied to lower layers
     * which ultimately results in a 3D tree.
     *
     * \param contact_nodes[in, out] The nodes in the space that need to be
     * dropped down. The nodes are dropped to lower layers inside the same
     * vector of layers.
     */
    void drop_nodes();

    void smooth_nodes();

    void smooth_nodes(const TreeSupport3D::TreeSupportSettings& config);

    /*! BBS: MusangKing: maximum layer height
     * \brief Optimize the generation of tree support by pre-planning the layer_heights
     *
    */

    std::vector<LayerHeightData> plan_layer_heights();
    // 多口径：按口径换算首层层高，改写贴床合并段的顶，由现有贴床折叠合成一层。
    void pin_first_support_slab();
    // 固定的支撑首层顶面高度，0 表示未固定（单口径、有筏层或无需固定）。
    coordf_t m_first_support_layer_z { 0. };
    /*!
     * \brief Creates points where support contacts the model.
     *
     * A set of points is created for each layer.
     * \param mesh The mesh to get the overhang areas to support of.
     * \param contact_nodes[out] A vector of mappings from contact points to
     * their tree nodes.
     * \param collision_areas For every layer, the areas where a generated
     * contact point would immediately collide with the model due to the X/Y
     * distance.
     * \return For each layer, a list of points where the tree should connect
     * with the model.
     */
    void generate_contact_points();

    /*!
     * \brief Add a node to the next layer.
     *
     * If a node is already at that position in the layer, the nodes are merged.
     */
    void insert_dropped_node(std::vector<SupportNode*>& nodes_layer, SupportNode* node);
    void create_tree_support_layers();
    // BBS multi-diameter: ramp the wall line width of the thin side of every nozzle change towards the
    // coarse side, so the two extrusions overlap. Only rendered base nodes within a short Z distance of a
    // change are touched, each capped at twice its own nozzle's default width. Runs right after folding.
    void smooth_line_width_multi_diameter();
    // BBS multi-diameter: fold the node chains onto the slab grid a coarse nozzle can extrude, and renumber
    // the per node layer counters into printed layers so draw_circles() classifies roof / roof_1st_layer /
    // base from them unchanged. Runs between smooth_nodes() and generate_support_ring_struts().
    void fold_nodes_multi_diameter();
    struct FoldCarrier
    {
        size_t   layer;
        coordf_t bottom_z;
    };
    // Carrier support layers of every slab that folded, ascending: one per node column, at the column's own
    // top inside the slab. A split carrier starts above its lower carrier rather than at the slab bottom.
    std::vector<std::vector<FoldCarrier>> m_fold_carriers;
    // Per support layer, the index into m_fold_carriers of the folded slab covering it, -1 for none.
    // Both are filled by fold_nodes_multi_diameter() and empty when nothing folded.
    std::vector<int>                 m_fold_slab_of_layer;
    // 第二轮仅合并主体的段顶支撑层（升序），其段内接触面保持细层，需在裁剪时让开。
    std::vector<size_t>              m_base_only_fold_layers;
    // Carriers of the same slab whose actual Z span covers layer_nr from above.
    std::vector<size_t> fold_carriers_above(size_t layer_nr) const;
    void generate_toolpaths();
    // get unscaled radius of node
    coordf_t calc_branch_radius(coordf_t base_radius, size_t layers_to_top, size_t tip_layers, double diameter_angle_scale_factor);
    // get unscaled radius(mm) of node based on the distance mm to top
    coordf_t calc_branch_radius(coordf_t base_radius, coordf_t mm_to_top, double diameter_angle_scale_factor, bool use_min_distance=true);
    coordf_t   calc_radius(coordf_t mm_to_top);
    coordf_t get_radius(const SupportNode* node);
    ExPolygons get_avoidance(coordf_t radius, size_t obj_layer_nr);
    // layer's expolygon expanded by radius+m_xy_distance
    ExPolygons get_collision(coordf_t radius, size_t layer_nr);
    // get Polygons instead of ExPolygons
    Polygons get_collision_polys(coordf_t radius, size_t layer_nr);

    // similar to SupportMaterial::trim_support_layers_by_object
    Polygons get_trim_support_regions(
        const PrintObject& object,
        SupportLayer* support_layer_ptr,
        const coordf_t       gap_extra_above,
        const coordf_t       gap_extra_below,
        const coordf_t       gap_xy);
};

} // namespace BS
} // namespace Slic3r

#endif /* TREESUPPORT_H */
