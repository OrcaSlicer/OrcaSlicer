#ifndef slic3r_Print_hpp_
#define slic3r_Print_hpp_

#include "Config.hpp"
#include "Model.hpp"
#include "Polygon.hpp"
#include "Fill/FillBase.hpp"
#include "Polyline.hpp"
#include "ExtrusionEntity.hpp"
#include "Geometry.hpp"
#include "CommonDefs.hpp"
#include "PrintBase.hpp"
#include "FilamentCompaction.hpp"
#include "Fill/FillAdaptive.hpp"
#include "Fill/FillLightning.hpp"
#include "Fill/AdaptiveInfillField.hpp"

#include "BoundingBox.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "Flow.hpp"
#include "Point.hpp"
#include "PrintConfig.hpp"
#include "MachineTopology.hpp"
#include "FilamentGroupUtils.hpp"
#include "Slicing.hpp"
#include "TriangleMesh.hpp"
#include "TriangleMeshSlicer.hpp"
#include "GCode/ToolOrdering.hpp"
#include "LaneLayout.hpp"
#include "GCode/WipeTower.hpp"
#include "GCode/WipeTower2.hpp"
#include "GCode/ThumbnailData.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "Machine.hpp"
#include "MultiMaterialSegmentation.hpp"
#include "BeltBrim.hpp"
#include "BeltTransform.hpp"
#include "ObjectID.hpp"
#include "TriangleSelector.hpp"
#include "libslic3r.h"

#include <Eigen/Geometry>

#include <cstddef>
#include <cmath>
#include <algorithm>
#include <functional>
#include <atomic>
#include <memory>
#include <map>
#include <math.h>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <utility>

#include "calib.hpp"

namespace Slic3r {

class SlicingErrors;

class GCode;
class Layer;
class ModelObject;
class Print;
class PrintObject;
class SupportLayer;
// BBS
class TreeSupportData;
class TreeSupport;
class ExtrusionLayers;
class PurgeTower;
namespace MultiNozzleUtils { class NozzleGroupResultBase; class LayeredNozzleGroupResult; }

#define MAX_OUTER_NOZZLE_DIAMETER   4
// BBS: move from PrintObjectSlice.cpp
struct VolumeSlices
{
    ObjectID                volume_id;
    std::vector<ExPolygons> slices;
};

struct groupedVolumeSlices
{
    int                     groupId = -1;
    std::vector<ObjectID>   volume_ids;
    ExPolygons              slices;
};

enum SupportNecessaryType {
    NoNeedSupp=0,
    SharpTail,
    Cantilever,
    LargeOverhang,
};

namespace FillAdaptive {
    struct Octree;
    struct OctreeDeleter;
    using OctreePtr = std::unique_ptr<Octree, OctreeDeleter>;
};

namespace FillLightning {
    class Generator;
    struct GeneratorDeleter;
    using GeneratorPtr = std::unique_ptr<Generator, GeneratorDeleter>;
}; // namespace FillLightning

// Print step IDs for keeping track of the print state.
// The Print steps are applied in this order.
enum PrintStep {
    psWipeTower,
    // Ordering of the tools on PrintObjects for a multi-material print.
    // psToolOrdering is a synonym to psWipeTower, as the Wipe Tower calculates and modifies the ToolOrdering,
    // while if printing without the Wipe Tower, the ToolOrdering is calculated as well.
    psToolOrdering = psWipeTower,
    psSkirtBrim,
    // Last step before G-code export, after this step is finished, the initial extrusion path preview
    // should be refreshed.
    psSlicingFinished = psSkirtBrim,
    psGCodeExport,
    psConflictCheck,
    psCount
};

enum PrintObjectStep {
    posSlice, posPerimeters,posEstimateCurledExtrusions, posPrepareInfill,
    posInfill, posIroning, posContouring, posSupportMaterial, posSimplifyPath, posSimplifySupportPath,
    // BBS
    posDetectOverhangsForLift,
    posSimplifyWall, posSimplifyInfill,
    posCount,
};

enum class SlicingPipelineStepPlugin {
    posSlice, posPerimeters, posEstimateCurledExtrusions, posPrepareInfill, posInfill, posIroning, posContouring,
    posSupportMaterial, posDetectOverhangsForLift, posSimplifyPath, psWipeTower, psSkirtBrim,
    // Fires from the GUI G-code export/post-process seam (PostProcessor.cpp), NOT from Print::process().
    // At this step the plugin edits the exported G-code file in place; see SlicingPipelinePluginCapability for the full contract.
    psGCodePostProcess
};

// A PrintRegion object represents a group of volumes to print
// sharing the same config (including the same assigned extruder(s))
class PrintRegion
{
public:
    PrintRegion() = default;
    PrintRegion(const PrintRegionConfig &config);
    PrintRegion(const PrintRegionConfig &config, const size_t config_hash, int print_object_region_id = -1, ObjectID gradient_volume_id = ObjectID()) : m_config(config), m_config_hash(config_hash), m_print_object_region_id(print_object_region_id), m_gradient_volume_id(gradient_volume_id) {}
    PrintRegion(PrintRegionConfig &&config);
    PrintRegion(PrintRegionConfig &&config, const size_t config_hash, int print_object_region_id = -1, ObjectID gradient_volume_id = ObjectID()) : m_config(std::move(config)), m_config_hash(config_hash), m_print_object_region_id(print_object_region_id), m_gradient_volume_id(gradient_volume_id) {}
    ~PrintRegion() = default;

// Methods NOT modifying the PrintRegion's state:
public:
    const PrintRegionConfig&    config() const throw() { return m_config; }
    size_t                      config_hash() const throw() { return m_config_hash; }
    // Identifier of this PrintRegion in the list of Print::m_print_regions.
    int                         print_region_id() const throw() { return m_print_region_id; }
    int                         print_object_region_id() const throw() { return m_print_object_region_id; }
    // Volume identity used to differentiate same-config regions when per-part gradient is enabled.
    // Default-constructed (invalid) means this region is not tied to a specific volume — preserves
    // existing behavior for all paths not using per_part_gradient.
    ObjectID                    gradient_volume_id() const throw() { return m_gradient_volume_id; }
	// 1-based extruder identifier for this region and role.
	unsigned int 				extruder(FlowRole role) const;
    Flow                        flow(const PrintObject &object, FlowRole role, double layer_height, bool first_layer = false) const;
    // Average diameter of nozzles participating on extruding this region.
    coordf_t                    nozzle_dmr_avg(const PrintConfig &print_config) const;
    // Average diameter of nozzles participating on extruding this region.
    coordf_t                    bridging_height_avg(const PrintConfig &print_config) const;

    // Collect 0-based extruder indices used to print this region's object.
	void                        collect_object_printing_extruders(const Print &print, std::vector<unsigned int> &object_extruders) const;
	static void                 collect_object_printing_extruders(const PrintConfig &print_config, const PrintRegionConfig &region_config, const bool has_brim, std::vector<unsigned int> &object_extruders);

// Methods modifying the PrintRegion's state:
public:
    void                        set_config(const PrintRegionConfig &config) { m_config = config; m_config_hash = m_config.hash(); }
    void                        set_config(PrintRegionConfig &&config) { m_config = std::move(config); m_config_hash = m_config.hash(); }
    void                        config_apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false)
                                        { m_config.apply_only(other, keys, ignore_nonexistent); m_config_hash = m_config.hash(); }
private:
    friend Print;
    friend void print_region_ref_inc(PrintRegion&);
    friend void print_region_ref_reset(PrintRegion&);
    friend int  print_region_ref_cnt(const PrintRegion&);

    PrintRegionConfig  m_config;
    size_t             m_config_hash;
    int                m_print_region_id { -1 };
    int                m_print_object_region_id { -1 };
    int                m_ref_cnt { 0 };
    // Per-part gradient: when non-invalid, this region belongs exclusively to one ModelVolume,
    // letting same-color volumes within a combined ModelObject be tracked separately for gradient
    // emission. Default invalid -> region keying behaves exactly as before.
    ObjectID           m_gradient_volume_id;
};

inline bool operator==(const PrintRegion &lhs, const PrintRegion &rhs) { return lhs.config_hash() == rhs.config_hash() && lhs.config() == rhs.config(); }
inline bool operator!=(const PrintRegion &lhs, const PrintRegion &rhs) { return ! (lhs == rhs); }

template<typename T>
class ConstVectorOfPtrsAdaptor {
public:
    // Returning a non-const pointer to const pointers to T.
    T * const *             begin() const { return m_data->data(); }
    T * const *             end()   const { return m_data->data() + m_data->size(); }
    const T*                front() const { return m_data->front(); }
    // BBS
    const T*                back()  const { return m_data->back(); }
    size_t                  size()  const { return m_data->size(); }
    bool                    empty() const { return m_data->empty(); }
    const T*                operator[](size_t i) const { return (*m_data)[i]; }
    const T*                at(size_t i) const { return m_data->at(i); }
    std::vector<const T*>   vector() const { return std::vector<const T*>(this->begin(), this->end()); }
protected:
    ConstVectorOfPtrsAdaptor(const std::vector<T*> *data) : m_data(data) {}
private:
    const std::vector<T*> *m_data;
};

typedef std::vector<Layer*>       LayerPtrs;
typedef std::vector<const Layer*> ConstLayerPtrs;
class ConstLayerPtrsAdaptor : public ConstVectorOfPtrsAdaptor<Layer> {
    friend PrintObject;
    ConstLayerPtrsAdaptor(const LayerPtrs *data) : ConstVectorOfPtrsAdaptor<Layer>(data) {}
};

typedef std::vector<SupportLayer*>        SupportLayerPtrs;
typedef std::vector<const SupportLayer*>  ConstSupportLayerPtrs;
class ConstSupportLayerPtrsAdaptor : public ConstVectorOfPtrsAdaptor<SupportLayer> {
    friend PrintObject;
    ConstSupportLayerPtrsAdaptor(const SupportLayerPtrs *data) : ConstVectorOfPtrsAdaptor<SupportLayer>(data) {}
};

// Single instance of a PrintObject.
// As multiple PrintObjects may be generated for a single ModelObject (their instances differ in rotation around Z),
// ModelObject's instancess will be distributed among these multiple PrintObjects.
struct PrintInstance
{
    // Parent PrintObject
    PrintObject 		*print_object;
    // Source ModelInstance of a ModelObject, for which this print_object was created.
	const ModelInstance *model_instance;
	// Shift of this instance's center into the world coordinates.
	Point 				 shift;
    
    BoundingBoxf3   get_bounding_box() const;
    Polygon get_convex_hull_2d();
    // SoftFever
    // 
    // instance id
    size_t               id{0};
    // Orca: unique id used by marlin/rrf cancel object feature
    size_t               unique_id{0};

    //BBS: instance_shift is too large because of multi-plate, apply without plate offset.
    Point shift_without_plate_offset() const;
};

typedef std::vector<PrintInstance> PrintInstances;

class PrintObjectRegions
{
public:
    // Bounding box of a ModelVolume transformed into the working space of a PrintObject, possibly
    // clipped by a layer range modifier.
    // Only Eigen types of Nx16 size are vectorized. This bounding box will not be vectorized.
    static_assert(sizeof(Eigen::AlignedBox<float, 3>) == 24, "Eigen::AlignedBox<float, 3> is not being vectorized, thus it does not need to be aligned");
    using BoundingBox = Eigen::AlignedBox<float, 3>;
    struct VolumeExtents {
        ObjectID             volume_id;
        BoundingBox          bbox;
    };

    struct VolumeRegion
    {
        // ID of the associated ModelVolume.
        const ModelVolume   *model_volume { nullptr };
        // Index of a parent VolumeRegion.
        int                  parent { -1 };
        // Pointer to PrintObjectRegions::all_regions, null for a negative volume.
        PrintRegion         *region { nullptr };
        // Pointer to VolumeExtents::bbox.
        const BoundingBox   *bbox { nullptr };
        // To speed up merging of same regions.
        const VolumeRegion  *prev_same_region { nullptr };
    };

    struct PaintedRegion
    {
        // 1-based extruder identifier.
        unsigned int     extruder_id;
        // Index of a parent VolumeRegion.
        int              parent { -1 };
        // Pointer to PrintObjectRegions::all_regions.
        PrintRegion     *region { nullptr };
    };

    struct LayerRangeRegions;

    struct FuzzySkinPaintedRegion
    {
        enum class ParentType { VolumeRegion, PaintedRegion };

        ParentType   parent_type { ParentType::VolumeRegion };
        // Index of a parent VolumeRegion or PaintedRegion.
        int          parent { -1 };
        // Pointer to PrintObjectRegions::all_regions.
        PrintRegion *region { nullptr };

        PrintRegion *parent_print_object_region(const LayerRangeRegions &layer_range) const;
        int          parent_print_object_region_id(const LayerRangeRegions &layer_range) const;
    };

    // One slice over the PrintObject (possibly the whole PrintObject) and a list of ModelVolumes and their bounding boxes
    // possibly clipped by the layer_height_range.
    struct LayerRangeRegions
    {
        t_layer_height_range        layer_height_range;
        // Config of the layer range, null if there is just a single range with no config override.
        // Config is owned by the associated ModelObject.
        const DynamicPrintConfig*   config { nullptr };
        // Volumes sorted by ModelVolume::id().
        std::vector<VolumeExtents>  volumes;

        // Sorted in the order of their source ModelVolumes, thus reflecting the order of region clipping, modifier overrides etc.
        std::vector<VolumeRegion>           volume_regions;
        std::vector<PaintedRegion>          painted_regions;
        std::vector<FuzzySkinPaintedRegion> fuzzy_skin_painted_regions;

        bool has_volume(const ObjectID id) const {
            auto it = lower_bound_by_predicate(this->volumes.begin(), this->volumes.end(), [id](const VolumeExtents &l) { return l.volume_id < id; });
            return it != this->volumes.end() && it->volume_id == id;
        }
    };

    std::vector<std::unique_ptr<PrintRegion>>   all_regions;
    std::vector<LayerRangeRegions>              layer_ranges;
    // Transformation of this ModelObject into one of the associated PrintObjects (all PrintObjects derived from a single modelObject differ by a Z rotation only).
    // This transformation is used to calculate VolumeExtents.
    Transform3d                                 trafo_bboxes;
    std::vector<ObjectID>                       cached_volume_ids;

    // Per-part gradient: the slot_per_part_enabled bit vector that produced these regions.
    // Print::apply compares it against the current one to detect a change that PrintRegionConfig
    // alone would not reveal, and regenerates the regions when it differs.
    std::vector<bool>                           last_slot_per_part_enabled;

    void ref_cnt_inc() { ++ m_ref_cnt; }
    void ref_cnt_dec() { if (-- m_ref_cnt == 0) delete this; }
    void clear() {
        all_regions.clear();
        layer_ranges.clear();
        cached_volume_ids.clear();
    }

private:
    friend class PrintObject;
    // Number of PrintObjects generated from the same ModelObject and sharing the regions.
    // ref_cnt could only be modified by the main thread, thus it does not need to be atomic.
    size_t                                      m_ref_cnt{ 0 };
};

class PrintObject : public PrintObjectBaseWithState<Print, PrintObjectStep, posCount>
{
private: // Prevents erroneous use by other classes.
    typedef PrintObjectBaseWithState<Print, PrintObjectStep, posCount> Inherited;

public:
    // Size of an object: XYZ in scaled coordinates. The size might not be quite snug in XY plane.
    const Vec3crd&               size() const			{ return m_size; }
    const PrintObjectConfig&     config() const         { return m_config; }
    void                         configBrimWidth(double m)      {m_config.brim_width.value = m; }
    ConstLayerPtrsAdaptor        layers() const         { return ConstLayerPtrsAdaptor(&m_layers); }
    ConstSupportLayerPtrsAdaptor support_layers() const { return ConstSupportLayerPtrsAdaptor(&m_support_layers); }
    const Transform3d&           trafo() const          { return m_trafo; }
    // Trafo with the center_offset() applied after the transformation, to center the object in XY before slicing.
    Transform3d                  trafo_centered() const
        { Transform3d t = this->trafo(); t.pretranslate(Vec3d(- unscale<double>(m_center_offset.x()), - unscale<double>(m_center_offset.y()), 0)); return t; }
    // trafo_centered() with the belt pre-slice transforms applied: the frame the layers were sliced in (Layer::slice_z).
    // Equal to trafo_centered() unless a belt rotation or pre-slice remap is active.
    Transform3d                  trafo_sliced() const;
    const PrintInstances&        instances() const      { return m_instances; }
    // Orca: Bounding box of each connected body, indexed by Layer::lslices_separated_component_ids.
    const std::vector<BoundingBox>& separated_body_bboxes() const { return m_separated_body_bboxes; }
    PrintInstances &instances() { return m_instances; }

    // Whoever will get a non-const pointer to PrintObject will be able to modify its layers.
    LayerPtrs&                   layers()               { return m_layers; }
    SupportLayerPtrs&            support_layers()       { return m_support_layers; }

    template<typename PolysType>
    static void remove_bridges_from_contacts(
        const Layer* lower_layer,
        const Layer* current_layer,
        float extrusion_width,
        PolysType* overhang_regions,
        float max_bridge_length = scale_(10),
        bool break_bridge=false);

    // Bounding box is used to align the object infill patterns, and to calculate attractor for the rear seam.
    // The bounding box may not be quite snug.
    BoundingBox                  bounding_box() const   { return BoundingBox(Point(- m_size.x() / 2, - m_size.y() / 2), Point(m_size.x() / 2, m_size.y() / 2)); }
    // Height is used for slicing, for sorting the objects by height for sequential printing and for checking vertical clearance in sequential print mode.
    // The height is snug.
    coord_t 				     height() const         { return m_size.z(); }
    double                      max_z() const         { return m_max_z; }
    // Top of the printed object above the bed, scaled: object_print_z_max of the slicing parameters, so the
    // raft and the Z shrinkage compensation count, as in the printable-height check of Print::validate().
    // On a belt printer that is the height in the tilted slicing frame, so the model's own top is used there.
    double                      print_z_max() const;
    // Centering offset of the sliced mesh from the scaled and rotated mesh of the model.
    const Point& 			     center_offset() const  { return m_center_offset; }
    const AdaptiveInfillField*       adaptive_infill_field(AdaptiveInfillMode mode) const { return m_adaptive_infill_fields[size_t(mode)].get(); }

    // BBS
    void generate_support_preview();
    const std::vector<VolumeSlices>& firstLayerObjSlice() const { return firstLayerObjSliceByVolume; }
    std::vector<VolumeSlices>& firstLayerObjSliceMod() { return firstLayerObjSliceByVolume; }
    const std::vector<groupedVolumeSlices>& firstLayerObjGroups() const { return firstLayerObjSliceByGroups; }
    std::vector<groupedVolumeSlices>& firstLayerObjGroupsMod() { return firstLayerObjSliceByGroups; }

    static bool                  has_brim(const PrintObjectConfig &config, const ModelObject &object) {
        return ((config.brim_type != btNoBrim && config.brim_width.value > 0.) || config.brim_type == btAutoBrim
            || (config.brim_type == btPainted && !object.brim_points.empty()))
            && ! has_raft(config);
    }
    bool                         has_brim() const       { return has_brim(this->config(), *this->model_object()); }

    // Belt brim.  A tilted belt needs its brim laid onto the belt plane over many
    // layers instead of as one flat first-layer ring, so it is generated by
    // BeltBrim.cpp and stored per layer here.  Deliberately separate from
    // has_brim(): that predicate feeds PrintRegion extruder collection, support
    // trimming and the spiral vase probe, and widening it would perturb belt
    // support output.
    bool                         has_belt_brim() const;
    // Brim filament for this object's belt brim, returned in the 1-based domain of
    // PrintRegion::outer_wall_filament_id and the raw values pushed into
    // LayerTools::extruders in ToolOrdering::collect_extruders (ToolOrdering reindexes
    // the whole list to 0-based afterwards).  brim_filament_id when set, else the lowest
    // positive outer_wall_filament_id over the printing regions, 1 if none is explicitly set.
    unsigned int                 belt_brim_filament() const;
    const std::vector<ExtrusionEntityCollection>& belt_brim_by_layer()       const { return m_belt_brim_by_layer; }
    const std::vector<BeltBrimBand>&              belt_brim_prologue()       const { return m_belt_brim_prologue; }
    void                         clear_belt_brim();
    void                         set_belt_brim(std::vector<ExtrusionEntityCollection> &&by_layer,
                                               std::vector<ExPolygons>                &&areas,
                                               std::vector<BeltBrimBand>              &&prologue);

    // BBS
    const ExtrusionEntityCollection& object_skirt() const {
        return m_skirt;
    }

    // This is the *total* layer count (including support layers)
    // this value is not supposed to be compared with Layer::id
    // since they have different semantics.
    size_t 			total_layer_count() const { return this->layer_count() + this->support_layer_count(); }
    size_t 			layer_count() const { return m_layers.size(); }
    void 			clear_layers();
    const Layer* 	get_layer(int idx) const { return m_layers[idx]; }
    Layer* 			get_layer(int idx) 		 { return m_layers[idx]; }
    // Get a layer exactly at print_z.
    const Layer*	get_layer_at_printz(coordf_t print_z) const;
    Layer*			get_layer_at_printz(coordf_t print_z);
    // Get a layer approximately at print_z.
    const Layer*	get_layer_at_printz(coordf_t print_z, coordf_t epsilon) const;
    Layer*			get_layer_at_printz(coordf_t print_z, coordf_t epsilon);
    int             get_layer_idx_get_printz(coordf_t print_z, coordf_t epsilon);
    // BBS
    const Layer*    get_layer_at_bottomz(coordf_t bottom_z, coordf_t epsilon) const;
    Layer*          get_layer_at_bottomz(coordf_t bottom_z, coordf_t epsilon);

    // Get the first layer approximately below print_z.
    const Layer*	get_first_layer_below_printz(coordf_t print_z, coordf_t epsilon) const;

    // print_z: top of the layer; slice_z: center of the layer.
    Layer*          add_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z);

    // BBS
    SupportLayer* add_tree_support_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z);
    std::shared_ptr<TreeSupportData> alloc_tree_support_preview_cache();
    void clear_tree_support_preview_cache() { m_tree_support_preview_cache.reset(); }

    size_t          support_layer_count() const { return m_support_layers.size(); }
    void            clear_support_layers();
    SupportLayer*   get_support_layer(int idx) { return idx<m_support_layers.size()? m_support_layers[idx]:nullptr; }
    const SupportLayer* get_support_layer_at_printz(coordf_t print_z, coordf_t epsilon) const;
    SupportLayer*   get_support_layer_at_printz(coordf_t print_z, coordf_t epsilon);
    SupportLayer*   add_support_layer(int id, int interface_id, coordf_t height, coordf_t print_z);
    SupportLayerPtrs::iterator insert_support_layer(SupportLayerPtrs::iterator pos, size_t id, size_t interface_id, coordf_t height, coordf_t print_z, coordf_t slice_z);

    // Initialize the layer_height_profile from the model_object's layer_height_profile, from model_object's layer height table, or from slicing parameters.
    // Returns true, if the layer_height_profile was changed.
    static bool     update_layer_height_profile(const ModelObject &model_object, const SlicingParameters &slicing_parameters, std::vector<coordf_t> &layer_height_profile);
    // Thinnest layer the object is sliced at: the smallest height of its layer height profile, which holds its
    // variable layer height and the heights of its layer ranges. The prime tower is sized for it before slicing.
    static coordf_t min_layer_height(const ModelObject &model_object, const SlicingParameters &slicing_parameters);

    // Collect the slicing parameters, to be used by variable layer thickness algorithm,
    // by the interactive layer height editor and by the printing process itself.
    // The slicing parameters are dependent on various configuration values
    // (layer height, first layer height, raft settings, print nozzle diameter etc).
    const SlicingParameters&    slicing_parameters() const { return m_slicing_params; }
    // Orca: whether precise Z height shapes the layers of this object; see Print::precise_z_height_overridden().
    bool                        precise_z_height() const;
    // Orca: XYZ shrinkage compensation has introduced the const Vec3d &object_shrinkage_compensation parameter to the function below
    // Orca: tool_of_filament maps 0-based project filaments to the tools whose limits apply; -1 or absent keeps the filament's own number.
    static SlicingParameters    slicing_parameters(const DynamicPrintConfig &full_config, const ModelObject &model_object, float object_max_z, const Vec3d &object_shrinkage_compensation, std::vector<int> variant_index = std::vector<int>(), const std::vector<int> &tool_of_filament = {});

    size_t                      num_printing_regions() const throw() { return m_shared_regions->all_regions.size(); }
    const PrintRegion&          printing_region(size_t idx) const throw() { return *m_shared_regions->all_regions[idx].get(); }
    //FIXME returing all possible regions before slicing, thus some of the regions may not be slicing at the end.
    std::vector<std::reference_wrapper<const PrintRegion>> all_regions() const;
    const PrintObjectRegions*   shared_regions() const throw() { return m_shared_regions; }

    static bool                 has_support(const PrintObjectConfig &config)          { return config.enable_support || config.enforce_support_layers > 0; }
    static bool                 has_raft(const PrintObjectConfig &config)             { return config.raft_layers > 0; }
    static bool                 has_support_material(const PrintObjectConfig &config) { return has_support(config) || has_raft(config); }
    bool                        has_support()           const { return has_support(m_config); }
    // Whether the supports read the walls and the infill areas: to leave out bridges or to make room for thick ones.
    bool                        supports_depend_on_walls() const;
    bool                        has_raft()              const { return has_raft(m_config); }
    bool                        has_support_material()  const { return has_support_material(m_config); }
    // Checks if the model object is painted using the multi-material painting gizmo.
    bool                        is_mm_painted()         const { return this->model_object()->is_mm_painted(); }
    // Checks if the model object is painted using the fuzzy skin painting gizmo.
    bool                        is_fuzzy_skin_painted() const { return this->model_object()->is_fuzzy_skin_painted(); }

    // returns 0-based indices of extruders used to print the object (without brim, support and other helper extrusions)
    std::vector<unsigned int>   object_extruders() const;
    std::vector<unsigned int>   printing_extruders() const;

    // Called by make_perimeters()
    void slice();

    // Helpers to slice support enforcer / blocker meshes by the support generator.
    std::vector<Polygons>       slice_support_volumes(const ModelVolumeType model_volume_type) const;
    std::vector<Polygons>       slice_support_blockers() const { return this->slice_support_volumes(ModelVolumeType::SUPPORT_BLOCKER); }
    std::vector<Polygons>       slice_support_enforcers() const { return this->slice_support_volumes(ModelVolumeType::SUPPORT_ENFORCER); }
    // Preserve each connected region and its holes for perimeter clipping.
    std::vector<ExPolygons>     slice_single_volume_regions(const ModelVolume* volume) const;

    // Helpers to project custom facets on slices
    void project_and_append_custom_facets(bool seam, EnforcerBlockerType type, std::vector<Polygons>& expolys, std::vector<std::pair<Vec3f,Vec3f>>* vertical_points=nullptr) const;

    //BBS
    BoundingBox get_first_layer_bbox(float& area, float& layer_height, std::string& name);
    void         get_certain_layers(float start, float end, std::vector<LayerPtrs> &out, std::vector<BoundingBox> &boundingbox_objects);
    Points       get_instances_shift_without_plate_offset() const;
    PrintObject* get_shared_object() const { return m_shared_object; }
    void         set_shared_object(PrintObject *object);
    void         clear_shared_object();
    void         copy_layers_from_shared_object();
    void         copy_layers_overhang_from_shared_object();

    // BBS: Boundingbox of the first layer
    BoundingBox                 firstLayerObjectBrimBoundingBox;

    // BBS: returns 1-based indices of extruders used to print the first layer wall of objects
    std::vector<int>            object_first_layer_wall_extruders;

    // SoftFever
    size_t get_id() const { return m_id; }
    void set_id(size_t id) { m_id = id; }

  private:
    // to be called from Print only.
    friend class Print;

	PrintObject(Print* print, ModelObject* model_object, const Transform3d& trafo, PrintInstances&& instances);
	~PrintObject();

    void                    config_apply(const ConfigBase &other, bool ignore_nonexistent = false) { m_config.apply(other, ignore_nonexistent); }
    void                    config_apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false) { m_config.apply_only(other, keys, ignore_nonexistent); }
    PrintBase::ApplyStatus  set_instances(PrintInstances &&instances);
    // Invalidates the step, and its depending steps in PrintObject and Print.
    bool                    invalidate_step(PrintObjectStep step);
    // Invalidates all PrintObject and Print steps.
    bool                    invalidate_all_steps();
    // Invalidate steps based on a set of parameters changed.
    // It may be called for both the PrintObjectConfig and PrintRegionConfig.
    bool                    invalidate_state_by_config_options(
        const ConfigOptionResolver &old_config, const ConfigOptionResolver &new_config, const std::vector<t_config_option_key> &opt_keys);
    // If ! m_slicing_params.valid, recalculate.
    void                    update_slicing_parameters();

    static PrintObjectConfig object_config_from_model_object(const PrintObjectConfig &default_object_config, const ModelObject &object, size_t num_extruders, std::vector<int>& variant_index);

private:
    void make_perimeters();
    void prepare_infill();
    void infill();
    void ironing();
    bool need_z_contouring() const;
    void contour_z();
    // with_belt_brim = false leaves the belt brim to generate_belt_brim(), for a
    // caller that runs the support step of several objects in parallel.
    void generate_support_material(bool with_belt_brim = true);
    // The belt brim keeps clear of every object's layers and support layers, so
    // it has to run after all support steps finished.  A no-op unless a support
    // step left it pending.
    void generate_belt_brim();
    void estimate_curled_extrusions();
    void simplify_extrusion_path();

    /**
     * @brief Determines the unprintable filaments for each extruder based on its printable area.
     *
     * The returned array will always have the same size as the number of extruders.
     * If extruder num is 1, just return an empty vector.
     * If an extruder has no unprintable filaments, an empty set will also be returned
     *
     * @return A vector of sets representing unprintable filaments for each extruder
     */
    std::vector<std::set<int>> detect_extruder_geometric_unprintables() const;

    void slice_volumes();
    // Belt mode: shift the sliced layer grid (layer print_z and the belt floor
    // clipping shift) by delta, used by Print::_align_belt_purge_layers() to
    // snap the purge prism's layers onto the printed objects' layer grid.
    void belt_shift_layer_grid(double delta);
    // Belt mode: remove layers above z (cancel the purge prism past the last
    // toolchange). Returns how many layers were dropped.
    size_t belt_truncate_layers_above(coordf_t z);
    // Restore layers removed by belt_truncate_layers_above() before replanning.
    // Wipe-tower-only invalidations do not necessarily reslice the object, so
    // truncation must be reversible when later toolchanges move upward.
    void belt_restore_truncated_layers();
    // Belt purge prism, plastic saving: drop the fills on one layer that no
    // toolchange claimed. `claimed` reports whether an entity was overridden as
    // purge; everything else on that layer would otherwise print as solid infill
    // in the prism's own filament for nothing. Perimeters are never touched, so
    // the bar keeps a continuous wall along the belt.
    //
    // Entities are STASHED, not deleted, with their original positions -- the
    // same reversibility contract belt_truncate_layers_above() has, and the
    // reason the original version of this had to be removed: psWipeTower can
    // rerun without regenerating infill, and a later tool ordering may claim what
    // this one did not. Returns the number of entities dropped.
    size_t belt_drop_unclaimed_fills(Layer *layer, const std::function<bool(const ExtrusionEntity*)> &claimed);
    // Put every stashed fill back at its original index. Must run before a replan.
    void   belt_restore_dropped_fills();
    // Undo every edit _plan_belt_purge() made to this object's layers, leaving
    // m_layers exactly as the object steps produced it. Fills first: they point
    // into layers that are still live, and truncated layers were stashed whole
    // with their own fills untouched, so the two stashes never share an entity.
    // Print::process() calls this before any object step may rerun (those steps
    // regenerate per-layer content over m_layers only, so a stale stash would
    // otherwise be restored on top of fresh content); the plan calls it too.
    void   belt_undo_purge_plan() { belt_restore_dropped_fills(); belt_restore_truncated_layers(); }
    //BBS
    ExPolygons _shrink_contour_holes(double contour_delta, double hole_delta, const ExPolygons& polys) const;
    // BBS
    void detect_overhangs_for_lift();
    void clear_overhangs_for_lift();

   void _transform_hole_to_polyholes();

    // Has any support (not counting the raft).
    void detect_surfaces_type();
    void process_external_surfaces();
    void discover_vertical_shells();
    void bridge_over_infill();
    void clip_fill_surfaces();
    void discover_horizontal_shells();
    void combine_infill();
    void _generate_support_material();
    FillAdaptive::RegionOctrees prepare_adaptive_infill_data(
        const std::vector<std::pair<const Surface*, const Layer*>>& surfaces_w_layer) const;
    FillLightning::GeneratorPtr prepare_lightning_infill_data();
    AdaptiveInfillFields prepare_adaptive_infill_fields() const;

    // BBS
    SupportNecessaryType is_support_necessary();

    // XYZ in scaled coordinates
    Vec3crd									m_size;
    double                                  m_max_z;
    PrintObjectConfig                       m_config;
    // Translation in Z + Rotation + Scaling / Mirroring.
    Transform3d                             m_trafo = Transform3d::Identity();
    // Slic3r::Point objects in scaled G-code coordinates
    std::vector<PrintInstance>              m_instances;
    // The mesh is being centered before thrown to Clipper, so that the Clipper's fixed coordinates require less bits.
    // This is the adjustment of the  the Object's coordinate system towards PrintObject's coordinate system.
    Point                                   m_center_offset;

    // Object split into layer ranges and regions with their associated configurations.
    // Shared among PrintObjects created for the same ModelObject.
    PrintObjectRegions                     *m_shared_regions { nullptr };

    SlicingParameters                       m_slicing_params;
    LayerPtrs                               m_layers;
    LayerPtrs                               m_belt_truncated_layers;
    // Fills removed by belt_drop_unclaimed_fills(), owned by this vector until
    // restored or until clear_layers() deletes them. An entity is in exactly one
    // of the live collection or this stash, never both.
    struct BeltDroppedFill {
        Layer           *layer      { nullptr };
        size_t           region_idx { 0 };
        size_t           index      { 0 };   // position in the original fills.entities
        ExtrusionEntity *entity     { nullptr };
    };
    std::vector<BeltDroppedFill>            m_belt_dropped_fills;
    SupportLayerPtrs                        m_support_layers;
    // Belt brim, generated in posSupportMaterial by BeltBrim.cpp.  Object-local
    // slicing frame, one entry per object layer plus a prologue of brim-only
    // bands that print below the object's first layer.
    std::vector<ExtrusionEntityCollection>  m_belt_brim_by_layer;
    std::vector<ExPolygons>                 m_belt_brim_areas_by_layer;
    std::vector<BeltBrimBand>               m_belt_brim_prologue;
    // BBS
    std::shared_ptr<TreeSupportData>        m_tree_support_preview_cache;

    // this is set to true when LayerRegion->slices is split in top/internal/bottom
    // so that next call to make_perimeters() performs a union() before computing loops
    bool                    				m_typed_slices = false;

    FillAdaptive::RegionOctrees             m_adaptive_fill_octrees;
    std::vector<BoundingBox>                m_separated_body_bboxes;
    FillLightning::GeneratorPtr m_lightning_generator;
    AdaptiveInfillFields m_adaptive_infill_fields;

    std::vector < VolumeSlices >            firstLayerObjSliceByVolume;
    std::vector<groupedVolumeSlices>        firstLayerObjSliceByGroups;

    // BBS: per object skirt
    ExtrusionEntityCollection               m_skirt;

    PrintObject*                            m_shared_object{ nullptr };

    // Belt printer: global Z offset applied to this object's layers for shear positioning.
    double                                  m_belt_global_z_offset { 0.0 };
    // generate_support_material(false) finished and generate_belt_brim() has not run yet.
    bool                                    m_belt_brim_pending { false };
    // Belt printer: min_z of mesh after belt shear (before Z-shift), for z_offset calc.
    double                                  m_belt_min_z { 0.0 };
    // Belt printer: exact belt_floor_z_shift computed during posSlice from a
    // vertex-level scan of the post-transform mesh.  Cached separately from
    // m_slicing_params so that rebuilding m_slicing_params on a non-belt-affecting
    // invalidation (e.g. support config change) doesn't replace the exact value
    // with the bbox approximation seeded by create_from_config().  Cleared when
    // posSlice is invalidated.
    double                                  m_belt_floor_z_shift_cached { 0.0 };
    bool                                    m_belt_floor_z_shift_cache_valid { false };
public:
    double belt_global_z_offset() const { return m_belt_global_z_offset; }
private:


    // SoftFever
    // 
    // object id
    size_t               m_id{0};
    void apply_conical_overhang();

 public:
    //BBS: When printing multi-material objects, this settings will make slicer to clip the overlapping object parts one by the other.
    //(2nd part will be clipped by the 1st, 3rd part will be clipped by the 1st and 2nd etc).
    // This was a per-object setting and now we default enable it.
    static bool clip_multipart_objects;
    static bool infill_only_where_needed;
};

struct FakeWipeTower
{
    // generate fake extrusion
    Vec2f pos;
    float width;
    float height;
    float layer_height;// Due to variable layer height, this parameter may be not right.
    float depth;
    std::vector<std::pair<float, float>> z_and_depth_pairs;
    float brim_width;
    float rotation_angle;
    float cone_angle;
    Vec2d plate_origin;
    Vec2f rib_offset{0.f,0.f};
    std::map<float , Polylines> outer_wall; //wipe tower's true outer wall and brim

    void set_fake_extrusion_data(Vec2f p, float w, float h, float lh, float d, float bd, Vec2d o)
    {
        pos          = p;
        width        = w;
        height       = h;
        layer_height = lh;
        depth        = d;
        brim_width   = bd;
        plate_origin = o;
    }
    void set_fake_extrusion_data(const Vec2f& p, float w, float h, float lh, float d, const std::vector<std::pair<float, float>>& zad, float bd, float ra, float ca, const Vec2d& o)
    {
        pos = p;
        width = w;
        height = h;
        layer_height = lh;
        depth = d;
        z_and_depth_pairs = zad;
        brim_width = bd;
        rotation_angle = ra;
        cone_angle = ca;
        plate_origin = o;
    }

    void set_pos(Vec2f p) { pos = p+rib_offset; }
    void set_pos_and_rotation(const Vec2f& p, float rotation) { pos = p; rotation_angle = rotation; }

    std::vector<ExtrusionPaths> getFakeExtrusionPathsFromWipeTower() const
    {
        int   d         = scale_(depth);
        int   w         = scale_(width);
        int   bd        = scale_(brim_width);
        Point minCorner = {scale_(pos.x()), scale_(pos.y())};
        Point maxCorner = {minCorner.x() + w, minCorner.y() + d};

        std::vector<ExtrusionPaths> paths;
        for (float h = 0.f; h < height; h += layer_height) {
            ExtrusionPath path(ExtrusionRole::erWipeTower, 0.0, 0.0, layer_height);
            path.polyline = Polyline3(Polyline{{minCorner, {maxCorner.x(), minCorner.y()}, maxCorner, {minCorner.x(), maxCorner.y()}, minCorner}});
            paths.push_back({path});

            if (h == 0.f) { // add brim
                ExtrusionPath fakeBrim(ExtrusionRole::erBrim, 0.0, 0.0, layer_height);
                Point         wtbminCorner = {minCorner - Point{bd, bd}};
                Point         wtbmaxCorner = {maxCorner + Point{bd, bd}};
                fakeBrim.polyline          = Polyline3(Polyline{{wtbminCorner, {wtbmaxCorner.x(), wtbminCorner.y()}, wtbmaxCorner, {wtbminCorner.x(), wtbmaxCorner.y()}, wtbminCorner}});
                paths.back().push_back(fakeBrim);
            }
        }
        return paths;
    }

    ExtrusionLayers getTrueExtrusionLayersFromWipeTower() const;

    std::vector<ExtrusionPaths> getFakeExtrusionPathsFromWipeTower2() const
    {
        float h = height;
        float lh = layer_height;
        int   d = scale_(depth);
        int   w = scale_(width);
        int   bd = scale_(brim_width);
        Point minCorner = { -bd, -bd };
        Point maxCorner = { minCorner.x() + w + bd, minCorner.y() + d + bd };

        const auto [cone_base_R, cone_scale_x] = WipeTower2::get_wipe_tower_cone_base(width, height, depth, cone_angle);

        std::vector<ExtrusionPaths> paths;
        for (float hh = 0.f; hh < h; hh += lh) {
            
            if (hh != 0.f) {
                // The wipe tower may be getting smaller. Find the depth for this layer.
                size_t i = 0;
                for (i=0; i<z_and_depth_pairs.size()-1; ++i)
                    if (hh >= z_and_depth_pairs[i].first && hh < z_and_depth_pairs[i+1].first)
                        break;
                d = scale_(z_and_depth_pairs[i].second);
                minCorner = {0.f, -d/2 + scale_(z_and_depth_pairs.front().second/2.f)};
                maxCorner = { minCorner.x() + w, minCorner.y() + d };
            }


            ExtrusionPath path(ExtrusionRole::erWipeTower, 0.0, 0.0, lh);
            path.polyline = Polyline3(Polyline{{ minCorner, {maxCorner.x(), minCorner.y()}, maxCorner, {minCorner.x(), maxCorner.y()}, minCorner }});
            paths.push_back({ path });

            // We added the border, now add several parallel lines so we can detect an object that is fully inside the tower.
            // For now, simply use fixed spacing of 3mm.
            for (coord_t y=minCorner.y()+scale_(3.); y<maxCorner.y(); y+=scale_(3.)) {
                path.polyline = Polyline3(Polyline{{ {minCorner.x(), y}, {maxCorner.x(), y} }});
                paths.back().emplace_back(path);
            }

            // And of course the stabilization cone and its base...
            if (cone_base_R > 0.) {
                path.polyline.clear();
                double r = cone_base_R * (1 - hh/height);
                for (double alpha=0; alpha<2.01*M_PI; alpha+=2*M_PI/20.)
                    path.polyline.points.emplace_back(Point::new_scale(width/2. + r * std::cos(alpha)/cone_scale_x, depth/2. + r * std::sin(alpha)));
                paths.back().emplace_back(path);
                if (hh == 0.f) { // Cone brim.
                    for (float bw=brim_width; bw>0.f; bw-=3.f) {
                        path.polyline.clear();
                        for (double alpha=0; alpha<2.01*M_PI; alpha+=2*M_PI/20.) // see load_wipe_tower_preview, where the same is a bit clearer
                            path.polyline.points.emplace_back(Point::new_scale(
                                width/2. + cone_base_R * std::cos(alpha)/cone_scale_x * (1. + cone_scale_x*bw/cone_base_R),
                                depth/2. + cone_base_R * std::sin(alpha) * (1. + bw/cone_base_R))
                            );
                        paths.back().emplace_back(path);
                    }
                }
            }

            // Only the first layer has brim.
            if (hh == 0.f) {
                minCorner = minCorner + Point(bd, bd);
                maxCorner = maxCorner - Point(bd, bd);
            }
        }

        // Rotate and translate the tower into the final position.
        for (ExtrusionPaths& ps : paths) {
            for (ExtrusionPath& p : ps) {
                p.polyline.rotate(Geometry::deg2rad(rotation_angle));
                p.polyline.translate(scale_(pos.x()), scale_(pos.y()));
            }
        }

        return paths;
    }
};

struct WipeTowerData
{
    struct WipeTowerMeshData
    {
        Polygon      bottom;
        TriangleMesh real_wipe_tower_mesh;
        TriangleMesh real_brim_mesh;
    };
    // Following section will be consumed by the GCodeGenerator.
    // Tool ordering of a non-sequential print has to be known to calculate the wipe tower.
    // Cache it here, so it does not need to be recalculated during the G-code generation.
    ToolOrdering                                         &tool_ordering;
    // Cache of tool changes per print layer.
    std::unique_ptr<std::vector<WipeTower::ToolChangeResult>> priming;
    std::vector<std::vector<WipeTower::ToolChangeResult>> tool_changes;
    std::unique_ptr<WipeTower::ToolChangeResult>          final_purge;
    std::vector<float>                                    used_filament;
    int                                                   number_of_toolchanges;

    // Depth of the wipe tower to pass to GLCanvas3D for exact bounding box:
    float                                                 depth;
    // Effective width (a rib wall squares the tower): the estimate until generation, then the
    // generated width, so it never disagrees with depth.
    float                                                 width;
    std::vector<std::pair<float, float>>                  z_and_depth_pairs;
    float                                                 brim_width;
    float                                                 height;
    BoundingBoxf                                          bbx;//including brim
    Vec2f                                                 rib_offset;
    std::optional<WipeTowerMeshData>                      wipe_tower_mesh_data;//added rib_offset
    void clear() {
        priming.reset(nullptr);
        tool_changes.clear();
        final_purge.reset(nullptr);
        used_filament.clear();
        number_of_toolchanges = -1;
        depth = 0.f;
        width = 0.f;
        brim_width = 0.f;
        height = 0.f;
        rib_offset = Vec2f::Zero();
        wipe_tower_mesh_data  = std::nullopt;
    }
    void construct_mesh(float width, float depth, float height, float brim_width, bool is_rib_wipe_tower, float rib_width, float rib_length, bool fillet_wall, float cone_angle = 0.f);

private:
	// Only allow the WipeTowerData to be instantiated internally by Print, 
	// as this WipeTowerData shares reference to Print::m_tool_ordering.
	friend class Print;
	WipeTowerData(ToolOrdering &tool_ordering) : tool_ordering(tool_ordering) { clear(); }
	WipeTowerData(const WipeTowerData & /* rhs */) = delete;
	WipeTowerData &operator=(const WipeTowerData & /* rhs */) = delete;
};

struct PrintStatistics
{
    PrintStatistics() { clear(); }
    std::string                     estimated_normal_print_time;
    std::string                     estimated_silent_print_time;
    double                          total_used_filament;
    double                          total_extruded_volume;
    double                          total_cost;
    int                             total_toolchanges;
    double                          total_weight;
    double                          total_wipe_tower_cost;
    double                          total_wipe_tower_filament;
    unsigned int                    initial_tool;
    unsigned int                    initial_no_support_tool;
    // Orca: underscore-separated list of the filament types really extruded on the plate.
    std::string                     printing_filament_types;
    std::map<size_t, double>        filament_stats;

    // Config with the filled in print statistics.
    DynamicConfig           config() const;
    // Config with the statistics keys populated with placeholder strings.
    static DynamicConfig    placeholders();
    // Replace the print statistics placeholders in the path.
    std::string             finalize_output_path(const std::string &path_in) const;

    void clear() {
        total_used_filament    = 0.;
        total_extruded_volume  = 0.;
        total_cost             = 0.;
        total_toolchanges      = 0;
        total_weight           = 0.;
        total_wipe_tower_cost  = 0.;
        total_wipe_tower_filament = 0.;
        initial_tool           = 0;
        initial_no_support_tool = 0;
        printing_filament_types.clear();
        filament_stats.clear();
    }
    static const std::string FilamentUsedG;
    static const std::string FilamentUsedGMask;
    static const std::string TotalFilamentUsedG;
    static const std::string TotalFilamentUsedGMask;
    static const std::string TotalFilamentUsedGValueMask;
    static const std::string FilamentUsedCm3;
    static const std::string FilamentUsedCm3Mask;
    static const std::string FilamentUsedMm;
    static const std::string FilamentUsedMmMask;
    static const std::string FilamentCost;
    static const std::string FilamentCostMask;
    static const std::string TotalFilamentCost;
    static const std::string TotalFilamentCostMask;
    static const std::string TotalFilamentCostValueMask;
    static const std::string TotalFilamentUsedWipeTower;
    static const std::string TotalFilamentUsedWipeTowerValueMask;
    
};

typedef std::vector<PrintObject*>       PrintObjectPtrs;
typedef std::vector<const PrintObject*> ConstPrintObjectPtrs;
class ConstPrintObjectPtrsAdaptor : public ConstVectorOfPtrsAdaptor<PrintObject> {
    friend Print;
    ConstPrintObjectPtrsAdaptor(const PrintObjectPtrs *data) : ConstVectorOfPtrsAdaptor<PrintObject>(data) {}
};

typedef std::vector<PrintRegion*>       PrintRegionPtrs;
/*
typedef std::vector<const PrintRegion*> ConstPrintRegionPtrs;
class ConstPrintRegionPtrsAdaptor : public ConstVectorOfPtrsAdaptor<PrintRegion> {
    friend Print;
    ConstPrintRegionPtrsAdaptor(const PrintRegionPtrs *data) : ConstVectorOfPtrsAdaptor<PrintRegion>(data) {}
};
*/

struct StatisticsByExtruderCount
{
    // flush weight comes first,then comes filament change time
    FilamentChangeStats stats_by_single_extruder;
    FilamentChangeStats stats_by_multi_extruder_best;
    FilamentChangeStats stats_by_multi_extruder_curr;
    void clear() {
        stats_by_single_extruder.clear();
        stats_by_multi_extruder_best.clear();
        stats_by_multi_extruder_curr.clear();
    }
};

enum FilamentTempType {
    HighTemp=0,
    LowTemp,
    HighLowCompatible,
    Undefine
};

enum FilamentCompatibilityType {
    Compatible,
    HighLowMixed,
    //HighLowMixed,
    //HighMidMixed,
    InvalidTemperatureRange
};

// 0-based filament slots referenced by a model's printable objects, by how sure each is to extrude.
// Mixed slots are not expanded. Each tier is sorted and unique; a slot may be in several tiers.
struct ModelFilaments
{
    std::vector<unsigned int> parts;        // volume filaments, multi-material painting, height ranges
    std::vector<unsigned int> features;     // per-feature filaments of the parts' regions
    std::vector<unsigned int> wipe_tower;   // the wipe tower filament, when it is printed
    std::vector<unsigned int> tool_changes; // the plate's layer tool changes
    std::vector<unsigned int> support;      // support / interface filaments of objects printing support

    std::vector<unsigned int> all() const;
};

// AllConfigured counts every feature filament, printed or not, but only the paint of an object painted
// all over; Printed applies the feature gates.
enum class FeatureGate { AllConfigured, Printed };

// The complete print tray with possibly multiple objects.
class Print : public PrintBaseWithState<PrintStep, psCount>
{
private: // Prevents erroneous use by other classes.
    typedef PrintBaseWithState<PrintStep, psCount> Inherited;
    // Bool indicates if supports of PrintObject are top-level contour.
    typedef std::pair<PrintObject *, bool>         PrintObjectInfo;

public:
    using SlicingPipelineHookFn = std::function<void(Print&, const PrintObject*, SlicingPipelineStepPlugin)>;
    // Cross-layer injection (mirrors ConfigBase::set_resolve_capability_fn): the GUI/plugin
    // layer registers a dispatcher; libslic3r stays free of any plugin/Python dependency.
    static void set_slicing_pipeline_hook_fn(SlicingPipelineHookFn fn) { s_slicing_pipeline_hook_fn = std::move(fn); }

    Print() = default;
	virtual ~Print() { this->clear(); }

	PrinterTechnology	technology() const noexcept override { return ptFFF; }

    // Methods, which change the state of Print / PrintObject / PrintRegion.
    // The following methods are synchronized with process() and export_gcode(),
    // so that process() and export_gcode() may be called from a background thread.
    // In case the following methods need to modify data processed by process() or export_gcode(),
    // a cancellation callback is executed to stop the background processing before the operation.
    void                clear() override;
    bool                empty() const override { return m_objects.empty(); }
    // List of existing PrintObject IDs, to remove notifications for non-existent IDs.
    std::vector<ObjectID> print_object_ids() const override;

    ApplyStatus         apply(const Model &model, DynamicPrintConfig config, bool extruder_applied = false) override;

    const FilamentCompaction& filament_compaction() const { return m_filament_compaction; }

    void                process(long long *time_cost_with_cache = nullptr, bool use_cache = false) override;
    // Exports G-code into a file name based on the path_template, returns the file path of the generated G-code file.
    // If preview_data is not null, the preview_data is filled in for the G-code visualization (not used by the command line Slic3r).
    std::string         export_gcode(const std::string& path_template, GCodeProcessorResult* result, ThumbnailsGeneratorCallback thumbnail_cb = nullptr);
    //return 0 means successful
    int                 export_cached_data(const std::string& dir_path, bool with_space=false) override;
    int                 load_cached_data(const std::string& directory) override;

    // methods for handling state
    bool                is_step_done(PrintStep step) const { return Inherited::is_step_done(step); }
    // Returns true if an object step is done on all objects and there's at least one object.
    bool                is_step_done(PrintObjectStep step) const;
    // Returns true if the last step was finished with success.
    bool                finished() const override { return this->is_step_done(psGCodeExport); }

    bool                has_infinite_skirt() const;
    bool                has_skirt() const;
    bool                has_brim() const;
    // True when the belt is tilted enough that the BELT plane, not the bed plane, is
    // the adhesion surface.  The flat plate brim is geometrically meaningless then
    // and must not run, whatever the per-object brim settings say - in particular
    // brim_type "Auto", which has_brim() reports as enabled even at width 0.
    bool                has_tilted_belt() const;
    // True when at least one object actually gets a tilted-belt brim generated.
    // Implies has_tilted_belt(), but additionally requires the object's own brim
    // settings to ask for one.
    bool                has_belt_brim() const;
    //BBS
    bool                has_auto_brim() const    {
        return std::any_of(m_objects.begin(), m_objects.end(), [](PrintObject* object) { return object->config().brim_type == btAutoBrim; });
    }

    // Returns an empty string if valid, otherwise returns an error message.
    StringObjectException validate(std::vector<StringObjectException> *warnings = nullptr, Polygons* collison_polygons = nullptr, std::vector<std::pair<Polygon, float>>* height_polygons = nullptr) const override;
    // The per-object messages of a SlicingErrors, each prefixed with its object's name.
    std::string slicing_errors_message(const SlicingErrors &errors) const;
    double              skirt_first_layer_height() const;
    Flow                brim_flow() const;
    Flow                skirt_flow() const;

    std::vector<unsigned int> object_extruders() const;
    std::vector<unsigned int> support_material_extruders() const;
    std::vector<unsigned int> extruders(bool conside_custom_gcode = false) const;
    // Orca: resolved from the model alone, so it can run before apply() builds anything.
    static ModelFilaments collect_model_filaments(const Model &model, const PrintConfig &print_config,
                                                  const PrintObjectConfig &default_object_config,
                                                  const PrintRegionConfig &default_region_config,
                                                  size_t num_extruders, std::vector<int> &variant_index,
                                                  FeatureGate gate, bool with_wipe_tower);
    static ModelFilaments collect_model_filaments(const Model &model, const DynamicPrintConfig &full_config,
                                                  FeatureGate gate, bool with_wipe_tower);
    double              max_allowed_layer_height() const;
    bool                has_support_material() const;
    // Global spiral vase or any print region with per-height-range range_spiral_mode enabled.
    bool                has_spiral_mode() const;
    // Make sure the background processing has no access to this model_object during this call!
    void                auto_assign_extruders(ModelObject* model_object) const;

    const PrintConfig&          config() const { return m_config; }
    const PrintObjectConfig&    default_object_config() const { return m_default_object_config; }
    const PrintRegionConfig& default_region_config() const { return m_default_region_config; }
    ConstPrintObjectPtrsAdaptor objects() const { return ConstPrintObjectPtrsAdaptor(&m_objects); }
    PrintObject*                get_object(size_t idx) { return const_cast<PrintObject*>(m_objects[idx]); }
    const PrintObject*          get_object(size_t idx) const { return m_objects[idx]; }
    // PrintObject by its ObjectID, to be used to uniquely bind slicing warnings to their source PrintObjects
    // in the notification center.
    const PrintObject*          get_object(ObjectID object_id) const {
        auto it = std::find_if(m_objects.begin(), m_objects.end(),
            [object_id](const PrintObject *obj) { return obj->id() == object_id; });
        return (it == m_objects.end()) ? nullptr : *it;
    }
    // Orca: Old callers still expect object-keyed brim paths.
    std::map<ObjectID, ExtrusionEntityCollection>&
        get_brimMap() { return m_brimMap; }

    // How many of PrintObject::copies() over all print objects are there?
    // If zero, then the print is empty and the print shall not be executed.
    unsigned int                num_object_instances() const;

    // For Perl bindings.
    PrintObjectPtrs&            objects_mutable() { return m_objects; }
    PrintRegionPtrs&            print_regions_mutable() { return m_print_regions; }
    std::vector<size_t>         layers_sorted_for_object(float start, float end, std::vector<LayerPtrs> &layers_of_objects, std::vector<BoundingBox> &boundingBox_for_objects, VecOfPoints& objects_instances_shift);
    struct SkirtBrimGroup {
        struct Brim {
            ExtrusionEntityCollection brim;
            std::vector<ObjectInstanceID> instances;
            // Zero-based logical filament selected when the brim was planned.
            unsigned int filament_id { unsigned(-1) };
        };

        ExtrusionEntityCollection skirt;
        std::vector<ObjectInstanceID> instances;
        // Brims stay separate unless Combine brims merges colliding brims inside this group.
        std::vector<Brim>         brims;
    };

    const ExtrusionEntityCollection& skirt() const { return m_skirt; }
    const std::vector<SkirtBrimGroup>& skirt_brim_groups() const { return m_skirt_brim_groups; }
    bool has_shared_per_object_skirt() const { return m_has_shared_per_object_skirt; }
    // Convex hull of the 1st layer extrusions, for bed leveling and placing the initial purge line.
    // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
    // It does NOT encompass user extrusions generated by custom G-code,
    // therefore it does NOT encompass the initial purge line.
    // It does NOT encompass MMU/MMU2 starting (wipe) areas.
    const Polygon&                   first_layer_convex_hull() const { return m_first_layer_convex_hull; }

    const PrintStatistics&      print_statistics() const { return m_print_statistics; }
    PrintStatistics&            print_statistics() { return m_print_statistics; }

    const StatisticsByExtruderCount statistics_by_extruder() const { return m_statistics_by_extruder_count; }
    StatisticsByExtruderCount& statistics_by_extruder() { return m_statistics_by_extruder_count; }

    // Wipe tower support.
    bool                        has_wipe_tower() const { return has_wipe_tower(m_config); }
    static bool                 has_wipe_tower(const PrintConfig &config);
    // Orca: has_wipe_tower() only says the prime tower is enabled for a plate that may change filaments.
    // This says the plate prints a tower whatever slicing finds; when false, whether it does depends on
    // the support that slicing generates.
    bool                        wipe_tower_certain_before_slicing() const;
    // Orca: the layering a prime tower needs, all objects sharing their layers. Empty if they do.
    StringObjectException       validate_wipe_tower_layering() const;
    // Belt purge prism (belt-mode replacement for the wipe tower).
    bool                        has_belt_purge_tower() const;
    // Orca: precise Z height fits the last layers of each object to its own height. With a prime tower
    // and variable layer height on objects of different heights, that puts the last layers of a lower
    // object between the layers of the others. The tower can still print them, each joined to the tower
    // layer below (ToolOrdering::fill_wipe_tower_partitions()), but a joined layer holds the purges of
    // both, which makes the tower deeper. So precise Z height is left out of the whole print instead:
    // the objects stay on the same layers, and the last layer of a lower object ends where the shared
    // layers do, a fraction of a layer off its own top.
    // It keys on has_wipe_tower(), which reads the config, so it also applies when the tower turns out
    // not to be needed after slicing, such as support in another filament that no object needs. Keying
    // it on wipe_tower_certain_before_slicing() would keep precise Z there, but a plate whose support
    // does need the tower would then be refused after slicing.
    bool                        precise_z_height_overridden() const { return m_precise_z_height_overridden; }
    const WipeTowerData&        wipe_tower_data(size_t filaments_cnt = 0) const;
    const ToolOrdering& 		tool_ordering() const { return m_tool_ordering; }

    void update_filament_maps_to_config(std::vector<int> f_maps, std::vector<int> f_volume_maps = std::vector<int>{}, std::vector<int> f_nozzle_maps = std::vector<int>{});
    // Write-back for a selector (per-layer planned) grouping result. When a filament actually
    // migrates between nozzle variants, rebuilds the per-slot filament arrays so it holds one
    // slot per variant and recomputes the extruder retract overrides against the expanded
    // slots — update_filament_maps_to_config's single-slot rebuild cannot represent a
    // migration. A result without migration reduces to a single grouping and takes the
    // three-map write-back like the static paths.
    void update_to_config_by_nozzle_group_result(const MultiNozzleUtils::LayeredNozzleGroupResult& group_result);
    void apply_config_for_render(const DynamicConfig &config);

    // 1 based group ids
    std::vector<int> get_filament_maps() const;
    // The 1-based toolhead each project filament is sliced for, 0 for one the plate does not use.
    std::vector<int> planned_toolheads() const;
    FilamentMapMode  get_filament_map_mode() const;
    std::vector<int> get_filament_volume_maps() const;
    std::vector<int> get_filament_nozzle_maps() const;
    // get the group label of filament
    size_t get_extruder_id(unsigned int filament_id) const;

    // The region every extruder can reach,
    // i.e. the intersection of all per-extruder printable areas. Falls back to the full printable_area
    // for single-nozzle printers and whenever extruder_printable_area is not populated (all current
    // single/dual profiles), so the wipe-tower-center clamp is byte-identical to full-bed clamping there.
    Polygons get_extruder_shared_printable_polygon() const;

    // Logical (extruder, nozzle) grouping result produced by ToolOrdering during reorder.
    // Consumed by GCode via get_layered_nozzle_group_result()->get_nozzle_id(filament, layer) etc.
    void set_nozzle_group_result(std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase> result);
    std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase> get_nozzle_group_result() const { return m_nozzle_group_result; }
    std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> get_layered_nozzle_group_result() const { return m_layered_nozzle_group_result; }

    // True only when the project opts into the per-layer filament selector
    // (enable_filament_dynamic_map) in auto-for-flush mode on a Bambu two-extruder machine. Gates the
    // dynamic (per-layer) regroup branch in ToolOrdering::reorder_extruders_for_minimum_flush_volume,
    // the sequential (by-object) plan stitching in Print::process, and GCode's use of the cached
    // sequential plans. No profile sets the flag, so the static grouping path (byte-identical
    // output) is the only one taken unless the user enables the selector.
    bool is_dynamic_group_reorder() const;

    // Per-object tool orderings planned by the sequential (by-object) selector regroup with
    // cross-object nozzle-status threading. GCode export must consume these exact plans: a fresh
    // per-object construction would re-plan from a different seed and diverge from the published
    // stitched result. Empty on the static path.
    const std::map<const PrintObject*, ToolOrdering>& sequential_dynamic_orderings() const { return m_sequential_dynamic_orderings; }

    const std::vector<std::vector<DynamicPrintConfig>>& get_extruder_filament_info() const { return m_extruder_filament_info; }
    // Two-phase: the setter only stashes the payload, so Print::apply() can invalidate the grouping
    // steps once the inventory actually changed.
    void set_extruder_filament_info(const std::vector<std::vector<DynamicPrintConfig>>& filament_info)
    {
        m_pending_extruder_filament_info = filament_info;
        m_extruder_filament_info_pending = true;
    }

    // What the printer reports loaded at each rack hotend (the hotend's own filament, a lane or spool that feeds it, or
    // the trays of a unit bound to it), which the Auto For Match mode matches filaments against. Two-phase like
    // set_extruder_filament_info(). Kept by hotend, each hotend's entries in the order given (the filament feeding it
    // first), so the same spools listed from another hotend first, as after a hotend change, are no change.
    const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo>& get_nozzle_loaded_filament_info() const { return m_nozzle_loaded_filament_info; }
    void set_nozzle_loaded_filament_info(std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> info)
    {
        std::stable_sort(info.begin(), info.end(), [](const FilamentGroupUtils::NozzleLoadedFilamentInfo &lhs,
                                                      const FilamentGroupUtils::NozzleLoadedFilamentInfo &rhs) {
            return lhs.nozzle_id < rhs.nozzle_id;
        });
        m_pending_nozzle_loaded_filament_info = std::move(info);
        m_nozzle_loaded_filament_info_pending = true;
    }

    void set_geometric_unprintable_filaments(const std::vector<std::set<int>> &unprintables_filament_ids) { m_geometric_unprintable_filaments = unprintables_filament_ids; }
    std::vector<std::set<int>> get_geometric_unprintable_filaments() const { return m_geometric_unprintable_filaments;}

    void set_slice_used_filaments(const std::vector<unsigned int> &first_layer_used_filaments, const std::vector<unsigned int> &used_filaments){
        m_slice_used_filaments_first_layer = first_layer_used_filaments;
        m_slice_used_filaments = used_filaments;
    }
    std::vector<unsigned int> get_slice_used_filaments(bool first_layer) const { return first_layer ? m_slice_used_filaments_first_layer : m_slice_used_filaments;}
    void set_slice_used_mixed_filaments(const std::vector<unsigned int> &used_mixed_filaments) {
        m_slice_used_mixed_filaments = used_mixed_filaments;
    }
    const std::vector<unsigned int>& get_slice_used_mixed_filaments() const { return m_slice_used_mixed_filaments; }

    /**
    * @brief Determines the unprintable filaments for each extruder based on its physical attributes
    *
    * Currently, the criteria for determining unprintable filament include the following:
    * 1. TPU filaments can only be placed in the master extruder and must be grouped alone.
    * 2. We only support at most 1 tpu filament.
    * 3. An extruder can only accommodate filament with a hardness requirement lower than that of its nozzle.
    *
    * @param used_filaments Totally used filaments when slicing
    * @return A vector of sets representing unprintable filaments for each extruder.Return an empty vecto if extruder num is 1
    */
    std::vector<std::set<int>> get_physical_unprintable_filaments(const std::vector<unsigned int>& used_filaments) const;

    /**
    * @brief Determines the forbidden nozzle volume types for each used filament
    *
    * A filament may declare the extruder variants it supports. Every volume type offered by the
    * printer's extruders that the filament does not support is forbidden for that filament.
    * Hybrid volumes are ignored on both sides, and filaments declaring no variants are unrestricted.
    *
    * @param used_filaments Totally used filaments when slicing
    * @return A map from used filament index to the set of nozzle volume types it cannot print on
    */
    std::map<int, std::set<NozzleVolumeType>> get_filament_unprintable_flow(const std::vector<unsigned int> &used_filaments) const;

    std::vector<double> get_extruder_printable_height() const;
    std::vector<Polygons> get_extruder_printable_polygons() const;
    std::vector<Polygons> get_extruder_unprintable_polygons() const;

    bool                        enable_timelapse_print() const;

	std::string                 output_filename(const std::string &filename_base = std::string()) const override;

	std::string                 get_model_name() const;
	std::string                 get_plate_number_formatted() const;

    size_t                      num_print_regions() const throw() { return m_print_regions.size(); }
    const PrintRegion&          get_print_region(size_t idx) const  { return *m_print_regions[idx]; }
    const ToolOrdering&         get_tool_ordering() const { return m_wipe_tower_data.tool_ordering; }
    // The lane layout advice of the sliced print (see LaneLayout.hpp); set once the tool ordering is final.
    const std::optional<LaneLayoutAdvice>& lane_layout_advice() const { return m_lane_layout_advice; }

    //BBS: plate's origin related functions
    void set_plate_origin(Vec3d origin) { m_origin = origin; }
    const Vec3d get_plate_origin() const { return m_origin; }
    // IMEX firmware-managed zones: additional XY shift applied at gcode emission so the
    // primary zone's contents land at bed origin (0,0). Non-zero only when
    // `imex_firmware_managed_zones` is on AND the active mode is non-primary; Vec2d::Zero()
    // in every other case → byte-identical gcode output for everyone else.
    //
    // Derived, never pushed in: update_imex_slice_offset() recomputes it from the applied
    // config, so a headless slice gets the same shift a GUI slice does. It is a pure
    // function of the config + printable_area, so calling it twice is a no-op; process()
    // and export_gcode() both call it, which is what settles it ahead of every consumer
    // (the writer offset in export_gcode(), and translate_to_print_space()).
    void update_imex_slice_offset();
    Vec2d get_imex_slice_offset() const { return m_imex_slice_offset; }
    //BBS: export gcode from previous gcode file from 3mf
    void set_gcode_file_ready();
    void set_gcode_file_invalidated();
    // For the background thread that exported the G-code, when a step that then edits the file in place
    // (post-processing scripts or plugins) failed and may have left it half edited: the next run exports
    // the G-code again instead of reusing it.
    void invalidate_gcode_export_from_worker() { this->invalidate_step_from_worker(psGCodeExport); }
    void export_gcode_from_previous_file(const std::string& file, GCodeProcessorResult* result, ThumbnailsGeneratorCallback thumbnail_cb = nullptr);
    // Re-reads the moves and line offsets of `result` from its G-code file after the file was rewritten in
    // place (post-processing scripts or plugins), so the preview and its G-code window follow the file on
    // disk. Everything else in `result` was computed while slicing and is kept. If the file cannot be
    // re-read, the moves are kept and the line offsets are cleared, which hides the G-code window.
    void reload_gcode_moves(GCodeProcessorResult* result) const;
    //BBS: add modify_count logic
    int get_modified_count() const {return m_modified_count;}
    //BBS: add status for whether support used
    bool is_support_used() const {return m_support_used;}
    std::string get_conflict_string() const
    {
        std::string result;
        if (m_conflict_result) {
            result = "Found gcode path conflicts between object " + m_conflict_result.value()._objName1 + " and " + m_conflict_result.value()._objName2;
        }

        return result;
    }

    //BBS
    // warning, if given, names the instances printed later than their place in the object list to avoid a collision.
    static StringObjectException sequential_print_clearance_valid(const Print &print, Polygons *polygons = nullptr, std::vector<std::pair<Polygon, float>>* height_polygons = nullptr,
                                                                  StringObjectException *warning = nullptr);
    // Orca: pre-slice clearance check for a prime tower compacted by "No sparse layers".
    static StringObjectException compacted_wipe_tower_clearance_valid(const Print &print, Polygons *polygons = nullptr, std::vector<std::pair<Polygon, float>>* height_polygons = nullptr);
    ConflictResultOpt            get_conflict_result() const { return m_conflict_result; }

    // Return 4 wipe tower corners in the world coordinates (shifted and rotated), including the wipe tower brim.
    Points first_layer_wipe_tower_corners(bool check_wipe_tower_existance=true) const;

    //SoftFever
    bool is_BBL_printer() const { return m_machine.is_bambu(); }
    const Machine& machine() const { return m_machine; }
    void set_machine(const Machine& machine) { m_machine = machine; }
    bool                has_tpu_filament() const;
    // The tower design this print is built with.
    const PurgeTower&   purge_tower() const;
    WipeTowerType wipe_tower_type() const { return is_BBL_printer() ? WipeTowerType::Type1 : m_config.wipe_tower_type.value; }
    // The printer's multi-material hardware, built by apply() from the config and the reported capabilities. A reader
    // keeps the pointer while it reads, because apply() swaps in a new topology when the hardware changes.
    std::shared_ptr<const MachineTopology> topology() const { return std::atomic_load(&m_topology); }
    // What a printer agent reports before slicing, or std::nullopt when nothing reports, as offline. Like
    // set_extruder_filament_info(), the next apply() installs it.
    void set_reported_capabilities(std::optional<ReportedCapabilities> reported)
    {
        m_pending_reported_capabilities = std::move(reported);
        m_reported_capabilities_pending = true;
    }
    // Whether a printer agent reported the printer's capabilities.
    bool reports_capabilities() const { return m_reports_capabilities.load(); }
    // Whether the printer takes a filament_mapping when a print starts, by its report or its settings.
    bool takes_filament_mapping() const { return m_takes_filament_mapping.load(); }
    // Whether filament_map says which extruder prints each filament; if not, filament n prints on extruder n.
    bool filament_map_assigns_tools() const
    {
        return Slic3r::filament_map_assigns_tools(*topology(), m_machine.groups_filaments_onto_nozzles(), takes_filament_mapping());
    }
    // Whether a toolhead changes between filaments of its own, flushing with its flush volumes in the change G-code
    // while the tower only primes. It does on a printer with several toolheads that takes a filament_mapping or whose
    // lanes pick its tools, unless each filament of the plate has a toolhead of its own.
    bool flushes_per_toolhead() const
    {
        return (takes_filament_mapping() || topology()->lanes_pick_tools()) && !m_config.single_extruder_multi_material.value &&
               topology()->tools.size() > 1 && !m_one_filament_per_extruder.load();
    }
    // The diameter and flow type of the nozzle that prints a filament (1-based), with its diameter from
    // nozzle_diameter_for_filament(), which the line widths use.
    NozzleKind filament_nozzle(int filament_id) const
    {
        const bool assigns_tools = filament_map_assigns_tools();
        NozzleKind kind          = Slic3r::filament_nozzle(*topology(), starting_filament_map(m_config), assigns_tools, filament_id);
        kind.diameter            = nozzle_diameter_for_filament(m_config, filament_id, assigns_tools);
        return kind;
    }
    CalibMode& calib_mode() { return m_calib_params.mode; }
    const CalibMode calib_mode() const { return m_calib_params.mode; }
    void set_calib_params(const Calib_Params& params);
    const Calib_Params& calib_params() const { return m_calib_params; }
    Vec2d translate_to_print_space(const Vec2d &point) const;
    // Orca: precise counterpart of compacted_wipe_tower_clearance_valid(), run once the tower exists.
    void                validate_compacted_wipe_tower_clearance() const;
    float               get_wipe_tower_depth() const { return m_wipe_tower_data.depth; }
    BoundingBoxf        get_wipe_tower_bbx() const { return m_wipe_tower_data.bbx; }
    Vec2f               get_rib_offset() const { return m_wipe_tower_data.rib_offset; }
    const FakeWipeTower& get_fake_wipe_tower() const { return m_fake_wipe_tower; }
    // Where the tower is printed when the plate places it at `position` (plate-local), which it did not fit
    // once generated. Empty when the tower was not moved from `position`.
    std::optional<Vec2d> wipe_tower_moved_position(const Vec2d &position) const;
    // The position nearest `position` (plate-local) where the tower's `footprint` (relative to its position,
    // brim included) fits the printable area, clear of the objects and the exclusion areas.
    std::optional<Vec2d> nearest_fitting_wipe_tower_position(const Polygon &footprint, const Vec2d &position) const;

    void set_check_multi_filaments_compatibility(bool check) { m_need_check_multi_filaments_compatibility = check; }
    bool need_check_multi_filaments_compatibility() const { return m_need_check_multi_filaments_compatibility; }

    // scaled point
    Vec2d translate_to_print_space(const Point &point) const;
    static FilamentTempType get_filament_temp_type(const std::string& filament_type);
    static int get_hrc_by_nozzle_type(const NozzleType& type);
    static std::vector<std::string> get_incompatible_filaments_by_nozzle(const float nozzle_diameter, const std::optional<NozzleVolumeType> nozzle_volume_type = std::nullopt);
    static FilamentCompatibilityType check_multi_filaments_compatibility(
        const std::vector<std::string>& filament_types,
        const std::vector<int>& nozzle_temperatures,
        const std::vector<int>& nozzle_temperature_range_lows,
        const std::vector<int>& nozzle_temperature_range_highs);
    // similar to check_multi_filaments_compatibility, but the input is int, and may be negative (means unset)
    static bool is_filaments_compatible(const std::vector<int>& types);
    // get the compatible filament type of a multi-material object
    // Rule:
    // 1. LowTemp+HighLowCompatible=LowTemp
    // 2. HighTemp++HighLowCompatible=HighTemp
    // 3. LowTemp+HighTemp+...=HighLowCompatible
    // Unset types are just ignored.
    static int get_compatible_filament_type(const std::set<int>& types);

    bool is_all_objects_are_short() const {
        return std::all_of(this->objects().begin(), this->objects().end(), [&](PrintObject* obj) { return obj->print_z_max() < scale_(this->config().nozzle_height.value); });
    }

    // Post-slicing config-slot resolvers: map a (filament, layer) pair to the index of its
    // per-(extruder x volume type) column in the expanded variant arrays, cached by grouping context.
    // Orca: without use_cache, the filament resolver leaves the cache alone, for the G-code export
    // pipeline's cooling stage, which runs concurrently with the generator stage filling it.
    int get_filament_config_indx(int filament_id, int layer_id, bool use_cache = true);
    int get_nozzle_config_index(int filament_id, int layer_id);
    // Changes with the grouping result and the filament maps, so a caller may reuse a resolved slot
    // until it changes.
    size_t config_index_generation() const { return m_config_index_generation; }

    // Orca: Implement prusa's filament shrink compensation approach
    // Both are decided by apply() from the filaments the model uses, before the PrintObject transformations are built.
    // Returns if all used filaments have same shrinkage compensations.
    bool has_same_shrinkage_compensations() const { return m_same_shrinkage_compensations; }
    // Returns scaling for each axis representing shrinkage compensations in each axis.
    Vec3d shrinkage_compensation() const { return m_shrinkage_compensation; }

    float object_skirt_offset(const Polygon* hull = nullptr, const PrintObjectConfig* objconfig = nullptr) const;

protected:
    struct FilamentIndexKey
    {
        int              filament_id;
        ExtruderType     extruder;
        NozzleVolumeType nozzle_volume_type;

        bool operator==(const FilamentIndexKey &other) const
        {
            return filament_id == other.filament_id && extruder == other.extruder && nozzle_volume_type == other.nozzle_volume_type;
        }
    };

    struct PrintIndexKey
    {
        int              filament_id;
        int              extruder_id;
        ExtruderType     extruder;
        NozzleVolumeType nozzle_volume_type;

        bool operator==(const PrintIndexKey &other) const
        {
            return filament_id == other.filament_id && extruder_id == other.extruder_id && extruder == other.extruder && nozzle_volume_type == other.nozzle_volume_type;
        }
    };

    struct FilamentIndexKeyHash
    {
        std::size_t operator()(const FilamentIndexKey &k) const
        {
            size_t h1 = std::hash<int>{}(k.filament_id);
            size_t h2 = std::hash<int>{}(static_cast<int>(k.extruder));
            size_t h3 = std::hash<int>{}(static_cast<int>(k.nozzle_volume_type));
            return h1 ^ (h2 << 8) ^ (h3 << 12);
        }
    };
    struct PrintIndexKeyHash
    {
        std::size_t operator()(const PrintIndexKey &k) const
        {
            size_t h1 = std::hash<int>{}(k.filament_id);
            size_t h2 = std::hash<int>{}(k.extruder_id);
            size_t h3 = std::hash<int>{}(static_cast<int>(k.extruder));
            size_t h4 = std::hash<int>{}(static_cast<int>(k.nozzle_volume_type));
            return h1 ^ (h2 << 8) ^ (h3 << 12) ^ (h4 << 16);
        }
    };
    using FilamentIndexMap = std::unordered_map<FilamentIndexKey, int, FilamentIndexKeyHash>;
    using PrintIndexMap = std::unordered_map<PrintIndexKey, int, PrintIndexKeyHash>;
    int get_config_index(int filament_id, int layer_id, const std::vector<std::string> &variant_list, const std::vector<int>& self_index_list, FilamentIndexMap *index_map);
    int get_config_index(int filament_id, int layer_id, const std::vector<std::string> &variant_list, const std::vector<int>& self_index_list, PrintIndexMap &index_map);

    // Invalidates the step, and its depending steps in Print.
    bool                invalidate_step(PrintStep step);

private:
    //BBS
    static StringObjectException check_multi_filament_valid(const Print &print);

    bool                invalidate_state_by_config_options(const ConfigOptionResolver &new_config, const std::vector<t_config_option_key> &opt_keys);

    void                _make_skirt();
    // A tower that does not fit where it is placed is moved to the nearest spot where it does when
    // move_to_fit is set, and refused otherwise.
    void                _make_wipe_tower(bool move_to_fit = true);
    // Belt mode: route filament-change purging into the belt purge prism
    // (flush-into-objects) without generating a classic wipe tower.
    void                _plan_belt_purge();
    // Belt mode: shift the purge prism's layer grid to match the printed
    // objects' grid so toolchange layers find prism layers to purge into.
    void                _align_belt_purge_layers();
    void                finalize_first_layer_convex_hull();
    void                update_filament_self_index_cache();
    // Deduplicates, per filament, the (extruder type x volume type) variants the grouping
    // result routes it through; filaments the plan never routes get their default-map
    // assignment so the slot resolution never depends on the (mutable) filament_map. config
    // must carry extruder_type; returns false when it does not. Both the slice-time write-back
    // and the apply-time reproduction call this with m_ori_full_print_config so the two
    // expansions resolve identical slots.
    bool                collect_filament_variant_uses(const MultiNozzleUtils::LayeredNozzleGroupResult& group_result,
                                                      const DynamicPrintConfig& config,
                                                      std::unordered_map<int, std::vector<FilamentVariantUse>>& uses) const;

    // Islands of objects and their supports extruded at the 1st layer.
    Polygons            first_layer_islands() const;

    static SlicingPipelineHookFn s_slicing_pipeline_hook_fn;
    bool m_pipeline_plugin_active { false };
    void run_pipeline_hook(SlicingPipelineStepPlugin step, const PrintObject* object) {
        if (m_pipeline_plugin_active && s_slicing_pipeline_hook_fn)
            s_slicing_pipeline_hook_fn(*this, object, step);
    }

    static void append_model_object_extruders(const ModelObject &mo, std::vector<unsigned int> &extruders);
    static bool append_painted_everywhere_extruders(const PrintObjectConfig &config, const ModelObject &mo, std::vector<unsigned int> &extruders);
    static bool append_support_extruders(const PrintObjectConfig &config, unsigned int num_extruders, std::vector<unsigned int> &extruders);
    static void append_tool_change_extruders(const Model &model, size_t num_extruders, std::vector<unsigned int> &extruders);
    static void append_wipe_tower_extruder(const PrintConfig &config, std::vector<unsigned int> &extruders);
    // Orca: the tool numbers the G-code will command. Valid once psWipeTower has built the ordering.
    std::vector<unsigned int> emitted_tools() const;
    void        update_shrinkage_compensation(size_t num_extruders, std::vector<int> &variant_index);

    PrintConfig                             m_config;
    FilamentCompaction                      m_filament_compaction;
    // Orca: project slots the last slice showed never print; build_filament_compaction numbers them last.
    std::vector<int>                        m_filament_renumber_hint;
    // Why the plate's filaments could not be given their toolheads (DuplicateToolAssignment); validate() reports it.
    std::string                             m_filament_assignment_error;
    // Orca: must outlive apply(): PrintObjects keep raw pointers into the model sliced from.
    Model                                   m_compacted_model;
    PrintObjectConfig                       m_default_object_config;
    PrintRegionConfig                       m_default_region_config;
    PrintObjectPtrs                         m_objects;
    PrintRegionPtrs                         m_print_regions;
    bool                                    m_same_shrinkage_compensations { false };
    Vec3d                                   m_shrinkage_compensation { Vec3d::Ones() };
    
    Machine m_machine;

    // Ordered collections of extrusion paths to build skirt loops and brim.
    ExtrusionEntityCollection               m_skirt;
    std::vector<SkirtBrimGroup>             m_skirt_brim_groups;
    bool                                    m_has_shared_per_object_skirt { false };
    // Orca: Object-keyed brim paths kept for existing code.
    std::map<ObjectID, ExtrusionEntityCollection>         m_brimMap;
    // Zero-based logical filament selected for each object's brim.
    std::map<ObjectID, unsigned int>                       m_brimFilamentMap;
    // Orca: Actual brim paths keyed by object instance.
    std::map<ObjectInstanceID, ExtrusionEntityCollection> m_brimMapByInstance;
    // Orca: Translated brim areas keyed by instance, used to find touching brims.
    std::map<ObjectInstanceID, ExPolygons>                m_objectBrimAreasByInstance;
    // Convex hull of the 1st layer extrusions.
    // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
    // It does NOT encompass user extrusions generated by custom G-code,
    // therefore it does NOT encompass the initial purge line.
    // It does NOT encompass MMU/MMU2 starting (wipe) areas.
    Polygon                                 m_first_layer_convex_hull;
    Points                                  m_skirt_convex_hull;

    std::vector<std::vector<DynamicPrintConfig>> m_extruder_filament_info;
    // Payload handed to set_extruder_filament_info(), installed by Print::apply(). See the setter.
    std::vector<std::vector<DynamicPrintConfig>> m_pending_extruder_filament_info;
    bool                                       m_extruder_filament_info_pending { false };
    std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> m_nozzle_loaded_filament_info;
    std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> m_pending_nozzle_loaded_filament_info;
    bool                                       m_nozzle_loaded_filament_info_pending { false };
    std::shared_ptr<const MachineTopology>     m_topology { std::make_shared<const MachineTopology>() };
    // Read and written by apply() only; the slicing reads the two flags after it.
    std::optional<ReportedCapabilities>        m_reported_capabilities;
    std::atomic<bool>                          m_reports_capabilities { false };
    std::atomic<bool>                          m_takes_filament_mapping { false };
    // The settings say so and no report overrides them, so apply() plans the plate's toolheads.
    std::atomic<bool>                          m_settings_take_mapping { false };
    // FilamentCompaction::one_filament_per_extruder(), for the slicing threads.
    std::atomic<bool>                          m_one_filament_per_extruder { false };
    // What filament_map_assigns_tools() gave when process() last ran, which the objects are sliced with.
    std::atomic<bool>                          m_map_assigns_tools_sliced { false };
    // Payload handed to set_reported_capabilities(), installed by Print::apply().
    std::optional<ReportedCapabilities>        m_pending_reported_capabilities;
    bool                                       m_reported_capabilities_pending { false };

    // Logical (extruder, nozzle) grouping result, set by ToolOrdering during reorder.
    std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase> m_nozzle_group_result;
    // m_nozzle_group_result narrowed to the layer-aware type; only set_nozzle_group_result() assigns
    // either.
    std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> m_layered_nozzle_group_result;

    // Sequential (by-object) selector plans, keyed by object; see sequential_dynamic_orderings().
    // Rebuilt (or cleared) on every process().
    std::map<const PrintObject*, ToolOrdering> m_sequential_dynamic_orderings;

    // Used to cache filament parameter information
    FilamentIndexMap m_filament_index_map;
    // Used to cache printer and process parameter information
    PrintIndexMap m_nozzle_index_map;
    size_t        m_config_index_generation{0};
    // Orca: filament ids already reported as missing a nozzle-group entry this slice. get_config_index()
    // falls back per-filament/per-layer in the g-code hot path, so this dedupes its log to once per
    // filament instead of flooding thousands of identical error lines. Cleared with the caches each slice.
    std::set<int> m_missing_nozzle_group_logged;
    // save the config value of "filament_self_index"
    std::vector<int> m_filament_self_index;

    // Following section will be consumed by the GCodeGenerator.
    ToolOrdering 							m_tool_ordering;
    WipeTowerData                           m_wipe_tower_data {m_tool_ordering};
    std::optional<LaneLayoutAdvice>         m_lane_layout_advice;

    // Estimated print time, filament consumed.
    PrintStatistics                         m_print_statistics;
    bool                                    m_support_used {false};
    bool                                    m_precise_z_height_overridden {false};
    StatisticsByExtruderCount               m_statistics_by_extruder_count;

    std::vector<unsigned int> m_slice_used_filaments;
    std::vector<unsigned int> m_slice_used_filaments_first_layer;
    // 0-based mixed (virtual) filament slots actually used on this plate.
    std::vector<unsigned int> m_slice_used_mixed_filaments;

    //BBS: plate's origin
    Vec3d   m_origin {0, 0, 0};
    Vec3d   m_applied_origin {0, 0, 0};
    // IMEX firmware-managed slice offset (plate-local primary-zone center, or zero).
    // Cache of update_imex_slice_offset(); nothing outside that function writes it.
    Vec2d   m_imex_slice_offset { Vec2d::Zero() };
    //BBS: modified_count
    int     m_modified_count {0};
    //BBS
    ConflictResultOpt m_conflict_result;
    FakeWipeTower     m_fake_wipe_tower;
    // The position the plate gave a tower that _make_wipe_tower() moved, as it did not fit there. apply()
    // keeps the moved tower while the plate still asks for this position.
    std::optional<Vec2d> m_wipe_tower_moved_from;
    bool              m_has_auto_filament_map_result{false};
    
    std::vector<std::set<int>> m_geometric_unprintable_filaments;

    //SoftFever: calibration
    Calib_Params m_calib_params;

    bool m_need_check_multi_filaments_compatibility{true};

    // To allow GCode to set the Print's GCodeExport step status.
    friend class GCode;
    // Allow PrintObject to access m_mutex and m_cancel_callback.
    friend class PrintObject;

    int object_skirt_loops(const Polygon* hull) const;
public:
    //BBS: this was a print config and now seems to be useless so we move it to here
    // ORCA: parameter below is now back to being a user option (min_skirt_length)
    //static float min_skirt_length;
};


// ---------------------------------------------------------------------------------------------
// Clearance rule for a prime tower compacted by wipe_tower_no_sparse_layers. Shared by the precise
// check that runs on the real extrusions, the pre-slice estimate that feeds the plater with collision
// polygons, and the plater's own live preview while the user drags the tower or an object around.
// Keeping the rule in one place is what stops those three from drifting apart and reporting different
// things for the same plate.
// ---------------------------------------------------------------------------------------------

// Half of a clearance distance, the share each of the two outlines carries. Sequential printing splits
// extruder_clearance_radius between the two object hulls this way; the tower checks split their
// clearances between the tower ring and the instance hull for the same reason, so that the two
// outlines the plater draws touch precisely when the check trips. The 0.2 mm comes off first: it is
// the rounding slack the sequential check applies, 0.1 mm per side.
inline double compacted_tower_half_clearance(double clearance) { return 0.5 * (clearance - 0.2); }

// Keep-out geometry a compacted tower projects onto the plate, derived from its bare footprint.
struct CompactedTowerZone
{
    // Footprint the checks work on: the raw outline grown by the spiral Z-hop envelope.
    Polygon     hull;
    // hull grown by half the toolhead radius; an object whose own half-grown hull reaches into it is
    // hit by the head body. This is also the ring the plater draws.
    Polygons    grown_body;
    // hull grown by half the bare nozzle cone radius, the innermost tier.
    Polygons    grown_nozzle;
    // hull bounding box, the Y band the rod sweeps.
    BoundingBox bbox_rod;
    // Full body clearance, of which grown_body carries half. Which of the two tiers applies is decided
    // per object rather than here; see compacted_wipe_tower_clearance().
    double      body_radius { 0. };

    bool empty() const { return hull.points.empty(); }
};

// Per-side padding a bare wipe tower outline needs before the clearance checks may treat it as the
// tower's footprint. Callers whose outline already carries the first-layer brim pass zero for it.
// Shared by the pre-slice estimate and the plater's live preview: both start from an outline that
// falls short of the printed tower in the same two ways, and padding them by different amounts is
// exactly how the preview and the validation behind it would end up disagreeing.
double compacted_tower_footprint_padding(const PrintConfig &config, double brim_width);

// Grow a bare tower footprint (bed frame, scaled) into its keep-out zone.
CompactedTowerZone compacted_wipe_tower_zone(const PrintConfig &config, const Polygon &tower_footprint);

// How far an object may rise above the compacted tower base before the toolhead hits it.
struct CompactedTowerClearance
{
    // Height the object may reach above the tower base. Zero means it may not rise at all.
    double allowed_rise;
    // Clearance that applies once the object stands clear of the toolhead in XY, i.e. rod or lid.
    double far_clearance;
    // The object sits within the toolhead radius, so the head body limits it rather than the rod.
    bool   near_body;
    // The object sits within the nozzle cone, so it may not rise above the tower at all.
    bool   near_nozzle;
    // Horizontal clearance this particular object has to keep from the tower: the full toolhead
    // radius once it rises past the nozzle cone, the bare cone while it stays below. It is what the
    // error message quotes and what the plater grows the object outline by.
    double body_clearance;
};

// object_rise is the height above the tower base that the caller is going to compare against
// allowed_rise. It also selects the horizontal tier, so the two cannot disagree.
CompactedTowerClearance compacted_wipe_tower_clearance(const PrintConfig &config, const CompactedTowerZone &zone,
                                                      const Polygon &inst_hull, double object_rise);

// This object was judged on a tier reaching past the bare nozzle cone, so the wide ring is the one its
// outline has to be drawn against.
inline bool compacted_tower_body_tier(const CompactedTowerClearance &clearance)
{
    return clearance.body_clearance > double(MAX_OUTER_NOZZLE_DIAMETER);
}

// Keep-out rings to draw around the tower. The nozzle one always applies; the wide body one is drawn
// only when some object on the plate is actually measured against it, otherwise it would show a
// keep-out zone no object can violate.
Polygons compacted_wipe_tower_rings(const CompactedTowerZone &zone, bool any_body_tier);

// Outline to hand the plater for an offending object: the instance hull grown by the same half
// clearance the check grew it by, which is CompactedTowerClearance::body_clearance for that object.
// Sequential printing reports its hulls the same way, and it doubles as the fix for the bare hull
// being unusable on screen, where drawn flat it hides under the object and drawn at the height limit
// it ends up buried inside the mesh.
Polygon compacted_wipe_tower_offender_outline(const Polygon &inst_hull, double body_clearance);

// The nozzle flow types among the printer's extruder variants that each used filament (0-based) has no variant for, read
// from a full config's filament_extruder_variant and filament_self_index. A filament that declares no variants is left
// out.
std::map<int, std::set<NozzleVolumeType>> filament_unprintable_flow(const ConfigBase                &full_config,
                                                                    const std::vector<std::string> &extruder_variant_list,
                                                                    const std::vector<unsigned int> &used_filaments);

} /* slic3r_Print_hpp_ */

#endif
