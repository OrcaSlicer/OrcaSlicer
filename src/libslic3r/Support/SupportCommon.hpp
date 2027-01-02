#ifndef slic3r_SupportCommon_hpp_
#define slic3r_SupportCommon_hpp_

#include "../BoundingBox.hpp"
#include "../Polygon.hpp"
#include "../Print.hpp"
#include "../libslic3r.h"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "SupportLayer.hpp"
#include "SupportParameters.hpp"
#include "../SupportMergePlan.hpp"
#include <cstddef>
#include <map>
#include "../Point.hpp"
#include "../libslic3r.h"
#include <utility>
#include <algorithm>
#include <cstddef>
#include <vector>

namespace Slic3r { class Fill; }
namespace Slic3r { class Flow; }
namespace Slic3r { struct SlicingParameters; }

namespace Slic3r {

class PrintObject;
class SupportLayer;

// Turn some of the base layers into base interface layers.
// For soluble interfaces with non-soluble bases, print maximum two first interface layers with the base
// extruder to improve adhesion of the soluble filament to the base.
// For Organic supports, merge top_interface_layers & top_base_interface_layers with the interfaces
// produced by this function.
std::pair<SupportGeneratorLayersPtr, SupportGeneratorLayersPtr> generate_interface_layers(
    const PrintObjectConfig           &config,
    const SupportParameters           &support_params,
    const SupportGeneratorLayersPtr   &bottom_contacts,
    const SupportGeneratorLayersPtr   &top_contacts,
    // Input / output, will be merged with output
    SupportGeneratorLayersPtr         &top_interface_layers,
    SupportGeneratorLayersPtr         &top_base_interface_layers,
    // Input, will be trimmed with the newly created interface layers.
    SupportGeneratorLayersPtr         &intermediate_layers,
    SupportGeneratorLayerStorage      &layer_storage);

// Subdivide classified support slabs for the tool that actually extrudes them.
// Geometry and contact Z boundaries stay fixed; base and interface can have different schedules.
void split_support_layers(SupportGeneratorLayersPtr &layers, SupportGeneratorLayerStorage &storage,
                          double height, double minimum, double first_layer_z, const std::vector<double> &boundaries = {});

// Apply per-tool deposition schedules after support geometry and contacts are classified.
void schedule_support_layers(const PrintObject &object, const SupportParameters &support_params,
                             SupportGeneratorLayerStorage &layer_storage,
                             SupportGeneratorLayersPtr &bottom_contacts, SupportGeneratorLayersPtr &top_contacts,
                             SupportGeneratorLayersPtr &intermediate_layers, SupportGeneratorLayersPtr &interface_layers,
                             SupportGeneratorLayersPtr &base_interface_layers);

// Generate raft layers, also expand the 1st support layer
// in case there is no raft layer to improve support adhesion.
SupportGeneratorLayersPtr generate_raft_base(
	const PrintObject				&object,
	const SupportParameters			&support_params,
	const SlicingParameters			&slicing_params,
	const SupportGeneratorLayersPtr &top_contacts,
	const SupportGeneratorLayersPtr &interface_layers,
	const SupportGeneratorLayersPtr &base_interface_layers,
	const SupportGeneratorLayersPtr &base_layers,
	SupportGeneratorLayerStorage    &layer_storage);

void tree_supports_generate_paths(ExtrusionEntitiesPtr &dst, const Polygons &polygons, const Flow &flow, const SupportParameters &support_params);

void fill_expolygons_with_sheath_generate_paths(
    ExtrusionEntitiesPtr &dst, const Polygons &polygons, Fill *filler, float density, ExtrusionRole role, const Flow &flow, const SupportParameters& support_params, bool with_sheath, bool no_sort);

// Return every logical filament which may be selected for this support role.
// An explicit assignment has one result; "current filament" is intentionally
// print-wide because Orca resolves it later while ordering tools and wiping.
std::vector<unsigned int> support_exclusion_filaments(
    const PrintObject &object,
    bool interface_material);

// Build conservative, object-local exclusion masks for generated support.
// `interface_material` selects the support-interface filament; false selects
// the base support filament. Each pair describes the actual extrusion slab.
std::vector<Polygons> support_exclusion_areas_for_layers(
    const PrintObject &object,
    const std::vector<std::pair<coordf_t, coordf_t>> &layer_z_ranges,
    bool interface_material);

// Remove exclusion volumes from every support and raft polygon category before
// SupportLayer installation and toolpath generation.
void trim_support_layers_by_exclusion_volumes(
    const PrintObject                     &object,
    const SupportGeneratorLayersPtr       &raft_layers,
    const SupportGeneratorLayersPtr       &bottom_contacts,
    const SupportGeneratorLayersPtr       &top_contacts,
    const SupportGeneratorLayersPtr       &intermediate_layers,
    const SupportGeneratorLayersPtr       &interface_layers,
    const SupportGeneratorLayersPtr       &base_interface_layers);

// Recombine continuous support columns without filling contact gaps or excluded regions.
void combine_support_layers(SupportGeneratorLayersPtr &layers, SupportGeneratorLayerStorage &storage,
                            double height, double first_layer_z, double minimum_width);

// returns sorted layers

// Multi nozzle diameter: the XY the merged bands occupy on object layer layer_idx. A band is extruded with its
// retained footprint from the band bottom up, so on its lower layers it occupies XY their lslices do not
// hold. Only patches spanning the layer count: marker copies reach down to the band's planned floor, below a
// locally clipped patch's own bottom_idx. Not unioned.
Polygons merged_band_footprint(const Layer &layer, size_t layer_idx);

// Multi nozzle diameter: merge the generated support areas into slabs a coarse nozzle can actually extrude, and
// report the filament every merged slab was planned for, keyed by its print_z.
//
// Runs after the support areas exist but before generate_support_layers() installs them, which is the only
// place where the support Z ladder can still be changed. Both the classic generator and the organic tree
// generator hand the same layer arrays to generate_support_layers(), so one pass covers both.
//
// cooldown_areas / lightning_infill_areas are rebuilt to use the support layer id generate_support_layers()
// will assign. per_layer_area_print_z carries the source grid's real Z coordinates when its indices do not
// already match the generated layer arrays. Pass nullptr when the generator has no per-grid areas.
// top_gap is the support to object gap the top contacts were placed with; negative means
// slicing_params.gap_support_object.
void merge_support_layers_multi_diameter(
    const PrintObject                               &object,
    const SupportParameters                         &support_params,
    const SlicingParameters                         &slicing_params,
    const SupportGeneratorLayersPtr                 &raft_layers,
    SupportGeneratorLayersPtr                       &bottom_contacts,
    SupportGeneratorLayersPtr                       &top_contacts,
    SupportGeneratorLayersPtr                       &intermediate_layers,
    SupportGeneratorLayersPtr                       &interface_layers,
    SupportGeneratorLayersPtr                       &base_interface_layers,
    std::map<coordf_t, SupportMergePlan::Candidate> &planned_filaments,
    std::map<coordf_t, SupportMergePlan::Candidate> &planned_interface_filaments,
    std::map<coordf_t, coordf_t>                     &planned_base_heights,
    std::map<coordf_t, coordf_t>                     &planned_interface_heights,
    const std::vector<coordf_t>                     *per_layer_area_print_z = nullptr,
    std::vector<ExPolygons>                         *cooldown_areas = nullptr,
    std::vector<ExPolygons>                         *lightning_infill_areas = nullptr,
    coordf_t                                         top_gap = -1.);

// Turn some of the base layers into base interface layers.
// For soluble interfaces with non-soluble bases, print maximum two first interface layers with the base
// extruder to improve adhesion of the soluble filament to the base.
// For Organic supports, merge top_interface_layers & top_base_interface_layers with the interfaces

SupportGeneratorLayersPtr generate_support_layers(
	PrintObject							&object,
    const SupportGeneratorLayersPtr     &raft_layers,
    const SupportGeneratorLayersPtr     &bottom_contacts,
    const SupportGeneratorLayersPtr     &top_contacts,
    const SupportGeneratorLayersPtr     &intermediate_layers,
    const SupportGeneratorLayersPtr     &interface_layers,
    const SupportGeneratorLayersPtr     &base_interface_layers);

// Produce the support G-code.
// Used by both classic and tree supports.
void generate_support_toolpaths(
	SupportLayerPtrs    				&support_layers,
	const PrintObjectConfig 			&config,
	const SupportParameters 			&support_params,
	const SlicingParameters 			&slicing_params,
    const SupportGeneratorLayersPtr 	&raft_layers,
    const SupportGeneratorLayersPtr   	&bottom_contacts,
    const SupportGeneratorLayersPtr   	&top_contacts,
    const SupportGeneratorLayersPtr   	&intermediate_layers,
	const SupportGeneratorLayersPtr   	&interface_layers,
    const SupportGeneratorLayersPtr   	&base_interface_layers);

// Iron the support interface surface that touches the model: fill polys_to_iron with the support ironing
// pattern and append the paths to dst as ironing extrusions.
// Used by both the organic and the normal tree support, so that they iron the same way.
void generate_support_ironing(
    ExtrusionEntitiesPtr    &dst,
    ExPolygons             &&polys_to_iron,
    const SupportParameters &support_params,
    const BoundingBox       &bbox_object,
    size_t                   layer_id,
    coordf_t                 print_z,
    float                    angle);

// FN_HIGHER_EQUAL: the provided object pointer has a Z value >= of an internal threshold.
// Find the first item with Z value >= of an internal threshold of fn_higher_equal.
// If no vec item with Z value >= of an internal threshold of fn_higher_equal is found, return vec.size()
// If the initial idx is size_t(-1), then use binary search.
// Otherwise search linearly upwards.
template<typename IteratorType, typename IndexType, typename FN_HIGHER_EQUAL>
IndexType idx_higher_or_equal(IteratorType begin, IteratorType end, IndexType idx, FN_HIGHER_EQUAL fn_higher_equal)
{
    auto size = int(end - begin);
    if (size == 0) {
        idx = 0;
    } else if (idx == IndexType(-1)) {
        // First of the batch of layers per thread pool invocation. Use binary search.
        int idx_low  = 0;
        int idx_high = std::max(0, size - 1);
        while (idx_low + 1 < idx_high) {
            int idx_mid  = (idx_low + idx_high) / 2;
            if (fn_higher_equal(begin[idx_mid]))
                idx_high = idx_mid;
            else
                idx_low  = idx_mid;
        }
        idx =  fn_higher_equal(begin[idx_low])  ? idx_low  :
              (fn_higher_equal(begin[idx_high]) ? idx_high : size);
    } else {
        // For the other layers of this batch of layers, search incrementally, which is cheaper than the binary search.
        while (int(idx) < size && ! fn_higher_equal(begin[idx]))
            ++ idx;
    }
    return idx;
}
template<typename T, typename IndexType, typename FN_HIGHER_EQUAL>
IndexType idx_higher_or_equal(const std::vector<T>& vec, IndexType idx, FN_HIGHER_EQUAL fn_higher_equal)
{
    return idx_higher_or_equal(vec.begin(), vec.end(), idx, fn_higher_equal);
}

// FN_LOWER_EQUAL: the provided object pointer has a Z value <= of an internal threshold.
// Find the first item with Z value <= of an internal threshold of fn_lower_equal.
// If no vec item with Z value <= of an internal threshold of fn_lower_equal is found, return -1.
// If the initial idx is < -1, then use binary search.
// Otherwise search linearly downwards.
template<typename IT, typename FN_LOWER_EQUAL>
int idx_lower_or_equal(IT begin, IT end, int idx, FN_LOWER_EQUAL fn_lower_equal)
{
    auto size = int(end - begin);
    if (size == 0) {
        idx = -1;
    } else if (idx < -1) {
        // First of the batch of layers per thread pool invocation. Use binary search.
        int idx_low  = 0;
        int idx_high = std::max(0, size - 1);
        while (idx_low + 1 < idx_high) {
            int idx_mid  = (idx_low + idx_high) / 2;
            if (fn_lower_equal(begin[idx_mid]))
                idx_low  = idx_mid;
            else
                idx_high = idx_mid;
        }
        idx =  fn_lower_equal(begin[idx_high]) ? idx_high :
              (fn_lower_equal(begin[idx_low ]) ? idx_low  : -1);
    } else {
        // For the other layers of this batch of layers, search incrementally, which is cheaper than the binary search.
        while (idx >= 0 && ! fn_lower_equal(begin[idx]))
            -- idx;
    }
    return idx;
}
template<typename T, typename FN_LOWER_EQUAL>
int idx_lower_or_equal(const std::vector<T*> &vec, int idx, FN_LOWER_EQUAL fn_lower_equal)
{
    return idx_lower_or_equal(vec.begin(), vec.end(), idx, fn_lower_equal);
}

// Belt floor: compute the belt-side half-plane polygon at a given print_z.
// Used to clip support polygons against the belt surface.
Polygons belt_floor_surface_polygon(
    const SlicingParameters &slicing_params, const PrintConfig &print_config,
    const PrintObject &object, coordf_t print_z);

// Build plate tilt: XY drift of gravity per unit of layer height, zero on a level plate.
// The tilt is capped below 90 degrees to keep the drift finite.
Vec2d build_plate_tilt_slope(const PrintConfig &print_config);

} // namespace Slic3r

#endif /* slic3r_SupportCommon_hpp_ */
