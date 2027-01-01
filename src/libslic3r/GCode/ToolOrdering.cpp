#include "AdaptiveLayerMerge.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Config.hpp"
#include "ExtrusionEntity.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/FilamentGroup.hpp"
#include "Print.hpp"
#include "ToolOrdering.hpp"
#include "../NozzleInventory.hpp"
#include "Layer.hpp"
#include "ClipperUtils.hpp"
#include "ParameterUtils.hpp"
#include "GCode/ToolOrderUtils.hpp"
#include "GCode/WipeTower.hpp"
#include "FilamentGroupUtils.hpp"
#include "MultiNozzleUtils.hpp"
#include "MachineTopology.hpp"
#include "FilamentMixer.hpp"
#include "LocalesUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "Utils.hpp"
#include "format.hpp"
#include "I18N.hpp"
#include "../BeltBrim.hpp"

#include <boost/log/trivial.hpp>
#include <vector>
#include <string>
#include <utility>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <functional>
#include <exception>
#include <memory>
#include <tuple>
#include <iostream>

// #define SLIC3R_DEBUG

// Make assert active if SLIC3R_DEBUG
#ifdef SLIC3R_DEBUG
    #define DEBUG
    #define _DEBUG
    #undef NDEBUG
#endif

#include <cassert>
#include <cstdio>
#include <limits>
#include <algorithm>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <unordered_map>

#include <libslic3r.h>
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/SurfaceCollection.hpp"

namespace Slic3r {

    //! macro used to mark string used at localization,
    //! return same string

#ifndef _L
#define _L(s) Slic3r::I18N::translate(s)
#endif

const static bool g_wipe_into_objects = false;
constexpr double similar_color_threshold_de2000 = 20.0;

static std::set<int>get_filament_by_type(const std::vector<unsigned int>& used_filaments, const PrintConfig* print_config, const std::string& type)
{
    std::set<int> target_filaments;
    for (unsigned int filament_id : used_filaments) {
        std::string filament_type = print_config->filament_type.get_at(filament_id);
        if (filament_type == type)
            target_filaments.insert(filament_id);
    }
    return target_filaments;
}


// Returns true in case that extruder a comes before b (b does not have to be present). False otherwise.
bool LayerTools::is_extruder_order(unsigned int a, unsigned int b) const
{
    if (a == b)
        return false;

    for (auto extruder : extruders) {
        if (extruder == a)
            return true;
        if (extruder == b)
            return false;
    }

    return false;
}

bool check_filament_printable_after_group(const std::vector<unsigned int> &used_filaments, const std::vector<int> &filament_maps, const PrintConfig *print_config)
{
    for (unsigned int filament_id : used_filaments) {
        std::string filament_type = print_config->filament_type.get_at(filament_id);
        int printable_status = print_config->filament_printable.get_at(filament_id);
        int extruder_idx = filament_maps[filament_id];
        if (!filament_printable_on_extruder(printable_status, extruder_idx)) {
            std::string error_msg = extruder_idx == 0 ? Slic3r::format(_L("Grouping error: %1% cannot be placed in the left nozzle"), filament_type) :
                                    extruder_idx == 1 ? Slic3r::format(_L("Grouping error: %1% cannot be placed in the right nozzle"), filament_type) :
                                                        // TRN %1% is a filament type, %2% the extruder number counted from 1.
                                                        Slic3r::format(_L("Grouping error: %1% cannot be placed on extruder %2%"), filament_type, extruder_idx + 1);
            throw Slic3r::RuntimeError(error_msg);
        }
    }
    return true;
}

// Return a zero based extruder from the region, or extruder_override if overriden.
// The region accessors below resolve mixed-color slots to the physical filament chosen for this
// layer by resolve_mixed_filaments(), because a virtual slot id is never a real tool. resolve_mixed()
// returns its argument unchanged for every filament that is not a mixed slot.
unsigned int LayerTools::wall_extruder_id(const PrintRegion &region) const
{
	assert(region.config().outer_wall_filament_id.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().outer_wall_filament_id.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

unsigned int LayerTools::sparse_infill_filament_id(const PrintRegion &region) const
{
	assert(region.config().sparse_infill_filament_id.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().sparse_infill_filament_id.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

unsigned int LayerTools::internal_solid_filament_id(const PrintRegion &region) const
{
	assert(region.config().internal_solid_filament_id.value > 0);
	unsigned int result = ((this->extruder_override == 0) ? region.config().internal_solid_filament_id.value : this->extruder_override) - 1;
	return resolve_mixed(result);
}

// 1 based filament of an island's extrusions; the tool ordering and the G-code export must agree on it.
static unsigned int region_filament(const ExtrusionEntityCollection &extrusions, const PrintRegionConfig &config)
{
    if (extrusions.has_infill()) {
        if (!extrusions.has_solid_infill())
            return config.sparse_infill_filament_id.value;
        // Orca: Gap fill takes the filament of the surface it fills.
        ExtrusionRole role = erNone;
        for (const ExtrusionEntity *ee : extrusions.entities)
            if (const ExtrusionRole er = ee->role(); er != erGapFill)
                role = (role == erNone || role == er) ? er : erMixed;
        if (role == erTopSolidInfill || role == erIroning)
            return config.top_surface_filament_id.value;
        if (role == erBottomSurface)
            return config.bottom_surface_filament_id.value;
        return config.internal_solid_filament_id.value;
    }
    // Orca: Classic gap fill lies inside the outer wall. With one wall, the inner wall filament is not in use.
    if (extrusions.role() == erGapFill)
        return config.wall_loops.value > 1 ? config.inner_wall_filament_id.value : config.outer_wall_filament_id.value;
    const ExtrusionEntitiesPtr &walls = extrusions.entities;
    return !walls.empty() && std::all_of(walls.begin(), walls.end(), [](const ExtrusionEntity *ee) { return is_inner_wall(*ee); }) ?
        config.inner_wall_filament_id.value : config.outer_wall_filament_id.value;
}

// Returns a zero based extruder this eec should be printed with, according to PrintRegion config or extruder_override if overriden.
unsigned int LayerTools::extruder(const ExtrusionEntityCollection &extrusions, const PrintRegion &region) const
{
	assert(region.config().outer_wall_filament_id.value > 0);
	assert(region.config().sparse_infill_filament_id.value > 0);
	assert(region.config().internal_solid_filament_id.value > 0);
	assert(region.config().top_surface_filament_id.value > 0);
	assert(region.config().bottom_surface_filament_id.value > 0);
	// 1 based extruder ID.
    const unsigned int extruder = this->extruder_override == 0 ? region_filament(extrusions, region.config()) : this->extruder_override;
    unsigned int result = (extruder == 0) ? 0 : extruder - 1;
    return resolve_mixed(result);
}

// Layer height the tower gaps are measured against. A multi-diameter plate printing with a single diameter is
// sliced at that nozzle's layer heights, which may be above or below the authored ones (as Bambu Studio).
static double object_max_layer_height(const PrintObject &object)
{
    return object.print()->single_diameter_layering_nozzle() > EPSILON ?
        object.slicing_parameters().max_layer_height : object.config().layer_height.value;
}

static double calc_max_layer_height(const PrintConfig &config, double max_object_layer_height)
{
    double max_layer_height = std::numeric_limits<double>::max();
    for (size_t i = 0; i < config.nozzle_diameter.values.size(); ++ i) {
        // max_layer_height may be shorter than the extruder count; get_at() clamps.
        double mlh = config.max_layer_height.get_at(i);
        if (mlh == 0.)
            mlh = 0.75 * config.nozzle_diameter.values[i];
        max_layer_height = std::min(max_layer_height, mlh);
    }
    // The Prusa3D Fast (0.35mm layer height) print profile sets a higher layer height than what is normally allowed
    // by the nozzle. This is a hack and it works by increasing extrusion width. See GH #3919.
    return std::max(max_layer_height, max_object_layer_height);
}

static double calc_min_layer_height(const PrintConfig &config)
{
    double min_layer_height = std::numeric_limits<double>::max();
    for (size_t i = 0; i < config.nozzle_diameter.values.size(); ++ i)
        min_layer_height = std::min(min_layer_height, config.min_layer_height.get_at(i));
    return config.nozzle_diameter.values.empty() ? 0. : min_layer_height;
}

//calculate the flush weight (first value) and filament change count(second value)
// Nozzle-aware flush-stat calculator. Resolves each
// filament in the print sequence to its physical nozzle via the grouping result and tracks a
// per-nozzle NozzleStatusRecorder, so flush weight and flush_filament_change_count are charged
// per physical nozzle. For single-nozzle-per-extruder printers (H2D/X1/...) nozzle_id == extruder_id,
// so every returned value is identical to the extruder-level calculation. Out-of-range
// filament ids resolve to no nozzle and are skipped.
static FilamentChangeStats calc_filament_change_info_by_toolorder(const PrintConfig* config, const MultiNozzleUtils::LayeredNozzleGroupResult& group_result, const std::vector<FlushMatrix>& flush_matrix, const std::vector<std::vector<unsigned int>>& layer_sequences)
{
    FilamentChangeStats ret;
    std::unordered_map<int, int> flush_volume_per_filament;

    MultiNozzleUtils::NozzleStatusRecorder recorder;
    int total_filament_change_count = 0;
    int total_flush_filament_change_count = 0;
    float total_filament_flush_weight = 0;

    int old_filament_id = -1;
    for (size_t layer_idx = 0; layer_idx < layer_sequences.size(); ++layer_idx) {
        const auto& ls = layer_sequences[layer_idx];
        for (const auto& filament : ls) {
            auto nozzle = group_result.get_nozzle_for_filament(filament, layer_idx);
            if (!nozzle)
                continue;

            int new_extruder_id           = nozzle->extruder_id;
            int new_nozzle_id_in_extruder = nozzle->group_id;
            int new_filament_id_in_nozzle = filament;
            int old_filament_id_in_nozzle = recorder.get_filament_in_nozzle(new_nozzle_id_in_extruder);

            bool filament_in_nozzle_change = old_filament_id_in_nozzle != -1 && new_filament_id_in_nozzle != old_filament_id_in_nozzle;
            bool filament_change           = old_filament_id != -1 && old_filament_id != new_filament_id_in_nozzle;

            if (filament_in_nozzle_change) {
                total_flush_filament_change_count++;
                int flush_volume = flush_matrix[new_extruder_id][old_filament_id_in_nozzle][new_filament_id_in_nozzle];
                flush_volume_per_filament[filament] += flush_volume;
            }
            if (filament_change)
                total_filament_change_count++;
            old_filament_id = new_filament_id_in_nozzle;
            recorder.set_nozzle_status(new_nozzle_id_in_extruder, new_filament_id_in_nozzle, new_extruder_id);
        }
    }

    for (auto& fv : flush_volume_per_filament) {
        float weight = config->filament_density.get_at(fv.first) * 0.001 * fv.second;
        total_filament_flush_weight += weight;
    }

    ret.filament_change_count       = total_filament_change_count;
    ret.flush_filament_change_count = total_flush_filament_change_count;
    ret.filament_flush_weight       = (int)total_filament_flush_weight;

    return ret;
}

static void apply_first_layer_order(const DynamicPrintConfig* config, std::vector<unsigned int>& tool_order);

void ToolOrdering::handle_dontcare_extruder(const std::vector<unsigned int>& tool_order_layer0)
{
    const PrintConfig* print_config = m_print_config_ptr;
    if (!print_config && m_print_object_ptr)
        print_config = &m_print_object_ptr->print()->config();

    if(m_layer_tools.empty() || tool_order_layer0.empty())
        return;

    // Reorder the extruders of first layer
    {
        LayerTools& lt = m_layer_tools[0];
        std::vector<unsigned int> layer0_extruders = lt.extruders;
        lt.extruders.clear();
        for (unsigned int extruder_id : tool_order_layer0) {
            auto iter = std::find(layer0_extruders.begin(), layer0_extruders.end(), extruder_id);
            if (iter != layer0_extruders.end()) {
                lt.extruders.push_back(extruder_id);
                *iter = (unsigned int)-1;
            }
        }

        for (unsigned int extruder_id : layer0_extruders) {
            if (extruder_id == 0)
                continue;

            if (extruder_id != (unsigned int)-1)
                lt.extruders.push_back(extruder_id);
        }

        // all extruders are zero
        // Multi-diameter mode: the first grid layer stays without a filament when no nozzle prints on it.
        const bool had_dontcare = std::find(layer0_extruders.begin(), layer0_extruders.end(), 0u) != layer0_extruders.end();
        if (lt.extruders.empty() && (had_dontcare || print_config == nullptr || ! print_config->multi_nozzle_diameter_mode.value)) {
            lt.extruders.push_back(tool_order_layer0[0]);
        }
    }

    int last_extruder_id = tool_order_layer0[0];
    if (! m_layer_tools[0].extruders.empty())
        last_extruder_id = m_layer_tools[0].extruders.back();
    else {
        // The first layer is empty: start from the first filament that prints.
        bool found = false;
        for (size_t layer_id = 1; layer_id < m_layer_tools.size() && ! found; ++ layer_id)
            for (const unsigned int extruder_id : m_layer_tools[layer_id].extruders)
                if (extruder_id != 0) {
                    last_extruder_id = extruder_id;
                    found = true;
                    break;
                }
    }
    for (int i = 1; i < m_layer_tools.size(); i++) {
        LayerTools& lt = m_layer_tools[i];

        // Extruders in lt.extruders are already sorted.

        if (lt.extruders.empty())
            continue;
        if (lt.extruders.size() == 1 && lt.extruders.front() == 0)
            lt.extruders.front() = last_extruder_id;
        else {
            if (lt.extruders.front() == 0)
                // Pop the "don't care" extruder, the "don't care" region will be merged with the next one.
                lt.extruders.erase(lt.extruders.begin());

            if (print_config == nullptr
                || print_config->toolchange_ordering == ToolChangeOrderingType::Default)
            {
                // Reorder the extruders to start with the last one.
                for (size_t i = 1; i < lt.extruders.size(); ++i) {
                    if (lt.extruders[i] == last_extruder_id) {
                        // Move the last extruder to the front.
                        std::rotate(
                            lt.extruders.begin(),
                            lt.extruders.begin() + i,
                            lt.extruders.begin() + i + 1
                        );
                        break;
                    }
                }
            }
        }
        last_extruder_id = lt.extruders.back();
    }

    // Reindex the extruders, so they are zero based, not 1 based.
    for (LayerTools& lt : m_layer_tools){
        for (unsigned int& extruder_id : lt.extruders) {
            assert(extruder_id > 0);
            --extruder_id;
        }
    }
}

void ToolOrdering::handle_dontcare_extruder(unsigned int last_extruder_id)
{
    const PrintConfig* print_config = m_print_config_ptr;
    if (!print_config && m_print_object_ptr)
        print_config = &m_print_object_ptr->print()->config();

    if(m_layer_tools.empty())
        return;
    if(last_extruder_id == (unsigned int)-1){
        // The initial print extruder has not been decided yet.
        // Initialize the last_extruder_id with the first non-zero extruder id used for the print.
        last_extruder_id = 0;
        for (size_t i = 0; i < m_layer_tools.size() && last_extruder_id == 0; ++ i) {
            const LayerTools &lt = m_layer_tools[i];
            for (unsigned int extruder_id : lt.extruders)
                if (extruder_id > 0) {
                    last_extruder_id = extruder_id;
                    break;
                }
        }
        if (last_extruder_id == 0)
            // Nothing to extrude.
            return;
    }else{
        // 1 based idx
        ++ last_extruder_id;
    }

    for (LayerTools &lt : m_layer_tools) {
        // Extruders in lt.extruders are already sorted.

        if (lt.extruders.empty())
            continue;
        if (lt.extruders.size() == 1 && lt.extruders.front() == 0)
            lt.extruders.front() = last_extruder_id;
        else {
            if (lt.extruders.front() == 0)
                // Pop the "don't care" extruder, the "don't care" region will be merged with the next one.
                lt.extruders.erase(lt.extruders.begin());

            if (print_config == nullptr
                || print_config->toolchange_ordering == ToolChangeOrderingType::Default)
            {
                // Reorder the extruders to start with the last one.
                for (size_t i = 1; i < lt.extruders.size(); ++i) {
                    if (lt.extruders[i] == last_extruder_id) {
                        // Move the last extruder to the front.
                        std::rotate(
                            lt.extruders.begin(),
                            lt.extruders.begin() + i,
                            lt.extruders.begin() + i + 1
                        );
                        break;
                    }
                }
            }

            if (lt == m_layer_tools[0]) {
                // On first layer with wipe tower, prefer a soluble extruder
                // at the beginning, so it is not wiped on the first layer.
                if (print_config && print_config->enable_prime_tower) {
                    for (size_t i = 0; i<lt.extruders.size(); ++i)
                        if (print_config->filament_soluble.get_at(lt.extruders[i]-1)) { // 1-based...
                            std::swap(lt.extruders[i], lt.extruders.front());
                            break;
                        }
                }

                // Then, if we specified the tool order, apply it now
                apply_first_layer_order(m_print_full_config, lt.extruders);
            }

        }
        last_extruder_id = lt.extruders.back();
    }

    // Reindex the extruders, so they are zero based, not 1 based.
    for (LayerTools &lt : m_layer_tools){
        for (unsigned int &extruder_id : lt.extruders) {
            assert(extruder_id > 0);
            -- extruder_id;
        }
    }
}

bool ToolOrdering::insert_wipe_tower_extruder()
{
    if (!m_print_config_ptr || !m_print_config_ptr->enable_prime_tower)
        return false;
    // Belt mode has no classic wipe tower; the dedicated wipe tower filament
    // must not inject extra toolchanges into the purge prism planning.
    if (m_print_config_ptr->belt_printer)
        return false;
    if (m_print_config_ptr->wipe_tower_filament == 0)
        return false;

    bool changed = false;
    const unsigned int wipe_extruder = (unsigned int)(m_print_config_ptr->wipe_tower_filament - 1);
    for (LayerTools &lt : m_layer_tools) {
        if (lt.wipe_tower_partitions > 0) {
            if (std::find(lt.extruders.begin(), lt.extruders.end(), wipe_extruder) == lt.extruders.end()) {
                lt.extruders.emplace_back(wipe_extruder);
                changed = true;
            }
        }
    }
    return changed;
}

// Keep each column supported through its last use, including gaps between model colors.
// Schedule the owning nozzle while the surrounding print is at that height.
static bool schedule_column_foundations(const Print &print, std::vector<LayerTools> &layers)
{
    const auto &config = print.config();
    if (!print.has_wipe_tower() || !has_extruder_layer_heights(config) ||
        config.single_extruder_multi_material.value || print.topology()->tools.size() < 2)
        return false;
    // Only the Type 2 generator builds separate columns at each tool's layer height.
    if (print.wipe_tower_type() != WipeTowerType::Type2)
        return false;

    std::map<unsigned, size_t> last_use;
    for (size_t i = 0; i < layers.size(); ++i)
        for (unsigned tool : layers[i].extruders)
            last_use[tool] = i;
    const double fallback = print.default_object_config().layer_height.value;
    double min_height = std::numeric_limits<double>::max(), max_height = 0.;
    for (const auto &[tool, last] : last_use) {
        const double height = extruder_layer_height_for_filament(config, tool + 1, fallback);
        min_height = std::min(min_height, height);
        max_height = std::max(max_height, height);
    }
    if (max_height - min_height <= 1e-3)
        return false;

    bool changed = false;
    for (const auto &[tool, last] : last_use) {
        const double height = extruder_layer_height_for_filament(config, tool + 1, fallback);
        // A thick tower band can span several object layers. Prefer any existing
        // visit in the band before adding a tower-only visit on its last layer.
        for (size_t i = 0; i <= last;) {
            if (!layers[i].has_wipe_tower || layers[i].extruders.empty()) {
                ++i;
                continue;
            }
            const double first_z = layers.front().wipe_tower_print_z;
            const double z = layers[i].wipe_tower_print_z;
            const double band_top = first_z + std::ceil((z - first_z - EPSILON) / height) * height;
            size_t destination = i;
            bool visited = false;
            do {
                if (layers[i].has_wipe_tower && !layers[i].extruders.empty()) {
                    destination = i;
                    visited |= layers[i].has_extruder(tool);
                }
                ++i;
            } while (i <= last && layers[i].print_z <= band_top + EPSILON);
            if (!visited) {
                layers[destination].extruders.push_back(tool);
                layers[destination].foundation_tools.push_back(tool);
                changed = true;
            }
        }
    }
    return changed;
}

void ToolOrdering::sort_and_build_data(const Print& print, unsigned int first_extruder, bool prime_multi_material)
{
    // if first extruder is -1, we can decide the first layer tool order before doing reorder function
    // so we shouldn't reorder first layer in reorder function
    bool reorder_first_layer = (first_extruder != (unsigned int)(-1));
    this->resolve_mixed_filaments(print.config());
    reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
    this->enforce_mixed_component_order();
    this->enforce_in_layer_order();
    m_sorted = true;

    double max_layer_height = 0.;
    double object_bottom_z = 0.;
    for (const auto& object : print.objects()) {
        for (const Layer* layer : object->layers()) {
            if (layer->has_extrusions()) {
                object_bottom_z = layer->print_z - layer->height;
                break;
            }
        }
        max_layer_height = std::max(max_layer_height, object_max_layer_height(*object));
    }

    max_layer_height = calc_max_layer_height(print.config(), max_layer_height);

    this->fill_wipe_tower_partitions(print.config(), object_bottom_z, max_layer_height);
    if (this->insert_wipe_tower_extruder()) {
        reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
        // Orca reorders a second time here (BBS has no such path); re-enforce so the
        // mixed sub-layer component order survives the extra pass.
        this->enforce_mixed_component_order();
        this->enforce_in_layer_order();
        this->fill_wipe_tower_partitions(print.config(), object_bottom_z, max_layer_height);
    }

    if (schedule_column_foundations(print, m_layer_tools))
        this->fill_wipe_tower_partitions(print.config(), object_bottom_z, max_layer_height);
    this->collect_extruder_statistics(prime_multi_material);
}

void ToolOrdering::sort_and_build_data(const PrintObject& object , unsigned int first_extruder, bool prime_multi_material)
{
    // if first extruder is -1, we can decide the first layer tool order before doing reorder function
    // so we shouldn't reorder first layer in reorder function
    bool reorder_first_layer = (first_extruder != (unsigned int)(-1));
    this->resolve_mixed_filaments(object.print()->config());
    reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
    this->enforce_mixed_component_order();
    m_sorted = true;

    double max_layer_height = calc_max_layer_height(object.print()->config(), object_max_layer_height(object));

    this->fill_wipe_tower_partitions(object.print()->config(), object.layers().front()->print_z - object.layers().front()->height, max_layer_height);
    if (this->insert_wipe_tower_extruder()) {
        reorder_extruders_for_minimum_flush_volume(reorder_first_layer);
        // Orca reorders a second time here (BBS has no such path); re-enforce so the
        // mixed sub-layer component order survives the extra pass.
        this->enforce_mixed_component_order();
        this->fill_wipe_tower_partitions(object.print()->config(), object.layers().front()->print_z - object.layers().front()->height, max_layer_height);
    }

    if (schedule_column_foundations(*object.print(), m_layer_tools))
        this->fill_wipe_tower_partitions(object.print()->config(), object.layers().front()->print_z - object.layers().front()->height, max_layer_height);
    this->collect_extruder_statistics(prime_multi_material);
}


// For the use case when each object is printed separately
// (print->config().print_sequence == PrintSequence::ByObject is true).
ToolOrdering::ToolOrdering(const PrintObject &object, unsigned int first_extruder, bool prime_multi_material)
{
    m_print_full_config = &object.print()->full_print_config();
    m_print_config_ptr = &object.print()->config();
    m_print_object_ptr = &object;
    m_print = const_cast<Print*>(object.print());
    if (object.layers().empty())
        return;

    // Initialize the print layers for just a single object.
    {
        // construct layer tools by z height
        std::vector<coordf_t> zs;
        zs.reserve(zs.size() + object.layers().size() + object.support_layers().size());
        // Match GCode::collect_layers_to_print() for tower-only rack grid steps.
        const bool keep_grid = object.print()->uses_multiple_nozzle_diameters() && !has_extruder_layer_heights(object);
        for (auto layer : object.layers())
            if (keep_grid || !layer->is_adaptive_merged_out())
                zs.emplace_back(layer->print_z);
        for (auto layer : object.support_layers())
            zs.emplace_back(layer->print_z);
        // Belt brim apron bands sit below the object's first layer and have no
        // layer of their own, but tools_for_layer() asserts an exact Z match, so
        // their print_z must be part of the ordering.
        for (const BeltBrimBand &band : object.belt_brim_prologue())
            zs.emplace_back(band.print_z);
        this->initialize_layers(zs);
    }

    // Collect extruders reuqired to print the layers. Add dontcare extruders
    this->collect_extruders(object, std::vector<std::pair<double, unsigned int>>());

    // BBS
    // Reorder the extruders to minimize tool switches.
    std::vector<unsigned int> first_layer_tool_order;
    if (first_extruder == (unsigned int) -1) {
        first_layer_tool_order = generate_first_layer_tool_order(object);
    }

    if (!first_layer_tool_order.empty()) {
        this->handle_dontcare_extruder(first_layer_tool_order);
    } else {
        this->handle_dontcare_extruder(first_extruder);
    }

    this->collect_extruder_statistics(prime_multi_material);

    double max_layer_height = calc_max_layer_height(object.print()->config(), object_max_layer_height(object));

    this->mark_skirt_layers(object.print()->config(), max_layer_height);
}

// For the use case when all objects are printed at once.
// (print->config().print_sequence == PrintSequence::ByObject is false).
ToolOrdering::ToolOrdering(const Print &print, unsigned int first_extruder, bool prime_multi_material)
{
    m_print_full_config = &print.full_print_config();
    m_print = const_cast<Print *>(&print);  // for update the context of print
    m_print_config_ptr = &print.config();

    // Initialize the print layers for all objects and all layers.
    coordf_t max_layer_height = 0.;
    {
        std::vector<coordf_t> zs;
        for (auto object : print.objects()) {
            zs.reserve(zs.size() + object->layers().size() + object->support_layers().size());
            const bool keep_grid = print.uses_multiple_nozzle_diameters() && !has_extruder_layer_heights(*object);
            for (auto layer : object->layers())
                if (keep_grid || !layer->is_adaptive_merged_out())
                    zs.emplace_back(layer->print_z);
            for (auto layer : object->support_layers())
                zs.emplace_back(layer->print_z);
            // See the single-object ctor: belt brim apron bands need their own
            // ordering entries or tools_for_layer() will assert.
            for (const BeltBrimBand &band : object->belt_brim_prologue())
                zs.emplace_back(band.print_z);

            max_layer_height = std::max(max_layer_height, object_max_layer_height(*object));
        }
        this->initialize_layers(zs);
    }
    max_layer_height = calc_max_layer_height(print.config(), max_layer_height);

	// Use the extruder switches from Model::custom_gcode_per_print_z to override the extruder to print the object.
	// Do it only if all the objects were configured to be printed with a single extruder.
	std::vector<std::pair<double, unsigned int>> per_layer_extruder_switches;
    CustomGCode::Info codes;

    // BBS
	if (auto num_filaments = unsigned(print.config().filament_diameter.size());
		num_filaments > 1 && print.object_extruders().size() == 1 && CustomGCode::tool_changes_active(print.full_print_config()) && // the current Print's configuration is CustomGCode::MultiAsSingle
        //BBS: replace model custom gcode with current plate custom gcode
        print.model().get_curr_plate_custom_gcodes().mode == CustomGCode::MultiAsSingle) {
		// Printing a single extruder platter on a printer with more than 1 extruder (or single-extruder multi-material).
		// There may be custom per-layer tool changes available at the model.
        codes.gcodes = this->codes_on_layers(print.model().get_curr_plate_custom_gcodes().gcodes);
        per_layer_extruder_switches = custom_tool_changes(codes, num_filaments);
	}

    // Collect extruders reuqired to print the layers.
    for (auto object : print.objects())
        this->collect_extruders(*object, per_layer_extruder_switches);
    if (! per_layer_extruder_switches.empty())
        this->collect_in_layer_extruders(codes.gcodes);

    // Reorder the extruders to minimize tool switches.
    std::vector<unsigned int> first_layer_tool_order;
    if (first_extruder == (unsigned int)-1) {
        first_layer_tool_order = generate_first_layer_tool_order(print);
    }

    if(!first_layer_tool_order.empty())
        this->handle_dontcare_extruder(first_layer_tool_order);
    else
        this->handle_dontcare_extruder(first_extruder);

    this->collect_extruder_statistics(prime_multi_material);

    this->mark_skirt_layers(print.config(), max_layer_height);
}

static void apply_first_layer_order(const DynamicPrintConfig* config, std::vector<unsigned int>& tool_order) {
    const ConfigOptionInts* first_layer_print_sequence_op = config->option<ConfigOptionInts>("first_layer_print_sequence");
    if (first_layer_print_sequence_op) {
        const std::vector<int>& print_sequence_1st = first_layer_print_sequence_op->values;
        if (print_sequence_1st.size() >= tool_order.size()) {
            std::sort(tool_order.begin(), tool_order.end(), [&print_sequence_1st](int lh, int rh) {
                auto lh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), lh);
                auto rh_it = std::find(print_sequence_1st.begin(), print_sequence_1st.end(), rh);

                if (lh_it == print_sequence_1st.end() || rh_it == print_sequence_1st.end())
                    return false;

                return lh_it < rh_it;
            });
        }
    }
}

// BBS
std::vector<unsigned int> ToolOrdering::generate_first_layer_tool_order(const Print& print)
{
    std::vector<unsigned int> tool_order;
    int initial_extruder_id = -1;
    std::map<int, double> min_areas_per_extruder;

    for (auto object : print.objects()) {
        const Layer* target_layer = nullptr;
        for(auto layer : object->layers()){
            for(auto layerm : layer->regions()){
                for(auto& expoly : layerm->raw_slices){
                    if (!offset_ex(expoly, -0.2 * scale_(print.config().initial_layer_line_width)).empty()) {
                        target_layer = layer;
                        break;
                    }
                }
                if(target_layer)
                    break;
            }
            if(target_layer)
                break;
        }

        if(!target_layer)
            return tool_order;

        for (auto layerm : target_layer->regions()) {
            int extruder_id = layerm->region().config().option("outer_wall_filament_id")->getInt();

            for (auto expoly : layerm->raw_slices) {
                const double nozzle_diameter = print.config().nozzle_diameter.get_at(0);
                const coordf_t initial_layer_line_width = print.config().get_abs_value("initial_layer_line_width", nozzle_diameter);

                if (offset_ex(expoly, -0.2 * scale_(initial_layer_line_width)).empty())
                    continue;

                double contour_area = expoly.contour.area();
                auto iter = min_areas_per_extruder.find(extruder_id);
                if (iter == min_areas_per_extruder.end()) {
                    min_areas_per_extruder.insert({ extruder_id, contour_area });
                }
                else {
                    if (contour_area < min_areas_per_extruder.at(extruder_id)) {
                        min_areas_per_extruder[extruder_id] = contour_area;
                    }
                }
            }
        }
    }

    double max_minimal_area = 0.;
    for (auto ape : min_areas_per_extruder) {
        auto iter = tool_order.begin();
        for (; iter != tool_order.end(); iter++) {
            if (min_areas_per_extruder.at(*iter) < min_areas_per_extruder.at(ape.first))
                break;
        }

        tool_order.insert(iter, ape.first);
    }

    apply_first_layer_order(m_print_full_config, tool_order);

    return tool_order;
}

std::vector<unsigned int> ToolOrdering::generate_first_layer_tool_order(const PrintObject& object)
{
    std::vector<unsigned int> tool_order;
    int initial_extruder_id = -1;
    std::map<int, double> min_areas_per_extruder;
    const Layer* target_layer = nullptr;
    for(auto layer : object.layers()){
        for(auto layerm : layer->regions()){
            for(auto& expoly : layerm->raw_slices){
                if (!offset_ex(expoly, -0.2 * scale_(object.config().line_width)).empty()) {
                    target_layer = layer;
                    break;
                }
            }
            if(target_layer)
                break;
        }
        if(target_layer)
            break;
    }

    if(!target_layer)
        return tool_order;

    for (auto layerm : target_layer->regions()) {
        int extruder_id = layerm->region().config().option("outer_wall_filament_id")->getInt();
        for (auto expoly : layerm->raw_slices) {
            const double nozzle_diameter = object.print()->config().nozzle_diameter.get_at(0);
            const coordf_t line_width = object.config().get_abs_value("line_width", nozzle_diameter);

            if (offset_ex(expoly, -0.2 * scale_(line_width)).empty())
                continue;

            double contour_area = expoly.contour.area();
            auto iter = min_areas_per_extruder.find(extruder_id);
            if (iter == min_areas_per_extruder.end()) {
                min_areas_per_extruder.insert({ extruder_id, contour_area });
            }
            else {
                if (contour_area < min_areas_per_extruder.at(extruder_id)) {
                    min_areas_per_extruder[extruder_id] = contour_area;
                }
            }
        }
    }

    double max_minimal_area = 0.;
    for (auto ape : min_areas_per_extruder) {
        auto iter = tool_order.begin();
        for (; iter != tool_order.end(); iter++) {
            if (min_areas_per_extruder.at(*iter) < min_areas_per_extruder.at(ape.first))
                break;
        }

        tool_order.insert(iter, ape.first);
    }

    apply_first_layer_order(m_print_full_config, tool_order);

    return tool_order;
}

void ToolOrdering::initialize_layers(std::vector<coordf_t> &zs)
{
    sort_remove_duplicates(zs);
    // Merge numerically very close Z values.
    for (size_t i = 0; i < zs.size();) {
        // Find the last layer with roughly the same print_z.
        size_t j = i + 1;
        coordf_t zmax = zs[i] + EPSILON;
        for (; j < zs.size() && zs[j] <= zmax; ++ j) ;
        // Assign an average print_z to the set of layers with nearly equal print_z.
        m_layer_tools.emplace_back(LayerTools(0.5 * (zs[i] + zs[j-1])));
        i = j;
    }
}

// Collect extruders reuqired to print layers.
void ToolOrdering::collect_extruders(const PrintObject &object, const std::vector<std::pair<double, unsigned int>> &per_layer_extruder_switches)
{
    // Extruder overrides are ordered by print_z.
    std::vector<std::pair<double, unsigned int>>::const_iterator it_per_layer_extruder_override;
	it_per_layer_extruder_override = per_layer_extruder_switches.begin();
    unsigned int extruder_override = 0;

    // Pre-compute 1-based IDs of mixed filament slots for per-object tracking.
    // mixed_slots_1based covers ALL mixed slots (needed by calc_slot_lh for
    // accurate layer height when a slot skips layers). gradient_slots_1based
    // and per_part_slots_1based are subsets for gradient-specific logic.
    std::set<unsigned int> mixed_slots_1based;
    std::set<unsigned int> gradient_slots_1based;
    std::set<unsigned int> per_part_slots_1based;
    {
        const PrintConfig &cfg       = object.print()->config();
        const auto        &is_mixed  = cfg.filament_is_mixed.values;
        const auto        &grad_flags = cfg.filament_mixed_gradient.values;
        const auto        &per_part_flags = cfg.filament_mixed_gradient_per_part.values;
        const auto        &comp_strs = cfg.filament_mixed_components.values;
        for (size_t i = 0; i < is_mixed.size(); ++i) {
            if (!is_mixed[i])
                continue;
            auto comps = parse_mixed_components(i < comp_strs.size() ? comp_strs[i] : "");
            if (comps.size() < 2)
                continue;
            mixed_slots_1based.insert(static_cast<unsigned int>(i + 1));
            // Gradient/per-part are only defined for 2-component slots; keep their
            // tracking limited to them (mirrors the is_gradient guard at resolve time).
            if (comps.size() != 2)
                continue;
            if (i >= grad_flags.size() || !grad_flags[i])
                continue;
            gradient_slots_1based.insert(static_cast<unsigned int>(i + 1));
            if (i < per_part_flags.size() && per_part_flags[i])
                per_part_slots_1based.insert(static_cast<unsigned int>(i + 1));
        }
    }

    // BBS: collect first layer extruders of an object's wall, which will be used by brim generator
    int layerCount = 0;
    std::vector<int> firstLayerExtruders;
    firstLayerExtruders.clear();
    // Multi-diameter mode: the lowest wall filament whose band starts on the bed, the one the brim is printed with,
    // and the print_z of that band's top.
    int    brim_filament = 0;
    double brim_print_z  = 0.;

    // Collect the object extruders.
    for (auto layer : object.layers()) {
        LayerTools &layer_tools = this->tools_for_layer(layer->print_z);

        m_object_all_layer_indices[&object].push_back(
            static_cast<size_t>(&layer_tools - m_layer_tools.data()));

        // Override extruder with the next
    	for (; it_per_layer_extruder_override != per_layer_extruder_switches.end() && it_per_layer_extruder_override->first < layer->print_z + EPSILON; ++ it_per_layer_extruder_override)
    		extruder_override = (int)it_per_layer_extruder_override->second;

        // Store the current extruder override (set to zero if no overriden), so that layer_tools.wiping_extrusions().is_overridable_and_mark() will use it.
        layer_tools.extruder_override = extruder_override;

        // Snapshot extruders before this object's regions to track new additions.
        const size_t ext_snapshot = layer_tools.extruders.size();

        // What extruders are required to print this object layer?
        for (const LayerRegion *layerm : layer->regions()) {
            const PrintRegion &region = layerm->region();
            // Multi-diameter mode: a merged first band reaches the bed while it is extruded above the first grid layer.
            const bool starts_at_object_base = std::any_of(
                layerm->adaptive_merge_patches.begin(), layerm->adaptive_merge_patches.end(),
                [](const AdaptiveMergePatch &patch) { return patch.group_top && patch.bottom_idx == 0; });

            if (! layerm->perimeters.entities.empty()) {
                bool something_nonoverriddable = true;

                if (m_print_config_ptr) { // in this case print->config().print_sequence != PrintSequence::ByObject (see ToolOrdering constructors)
                    something_nonoverriddable = false;
                    for (const auto& eec : layerm->perimeters.entities) // let's check if there are nonoverriddable entities
                        if (!layer_tools.wiping_extrusions().is_overriddable_and_mark(dynamic_cast<const ExtrusionEntityCollection&>(*eec), *m_print_config_ptr, object, region))
                            something_nonoverriddable = true;
                }

                if (something_nonoverriddable){
               		layer_tools.extruders.emplace_back((extruder_override == 0) ? region.config().outer_wall_filament_id.value : extruder_override);
                    const ExtrusionEntitiesPtr &islands = layerm->perimeters.entities;
                    const bool has_inner_wall = std::any_of(islands.begin(), islands.end(), [](const ExtrusionEntity *island) {
                        const ExtrusionEntitiesPtr &walls = static_cast<const ExtrusionEntityCollection*>(island)->entities;
                        return std::any_of(walls.begin(), walls.end(), [](const ExtrusionEntity *ee) { return is_inner_wall(*ee); });
                    });
                    if (extruder_override == 0 && region.config().wall_loops.value > 1 && has_inner_wall)
                        layer_tools.extruders.emplace_back(region.config().inner_wall_filament_id.value);
                    if (layerCount == 0 || starts_at_object_base) {
                        const int wall_filament = (extruder_override == 0) ? region.config().outer_wall_filament_id.value : extruder_override;
                        firstLayerExtruders.emplace_back(wall_filament);
                        // Only a band starting on the bed is as tall as its print_z, e.g. not the first layer above a raft.
                        if (std::abs(object.layers().front()->bottom_z()) <= EPSILON &&
                            (brim_filament == 0 || layer->print_z < brim_print_z - EPSILON ||
                             (layer->print_z < brim_print_z + EPSILON && wall_filament < brim_filament))) {
                            brim_filament = wall_filament;
                            brim_print_z  = layer->print_z;
                        }
                    }
                }

                layer_tools.has_object = true;
            }

            std::vector<unsigned int> fill_filaments;
            bool something_nonoverriddable = false;
            for (const ExtrusionEntity *ee : layerm->fills.entities) {
                // fill represents infill extrusions of a single island.
                const auto *fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                if (! fill->entities.empty())
                    fill_filaments.emplace_back(region_filament(*fill, region.config()));

                if (m_print_config_ptr) {
                    if (! layer_tools.wiping_extrusions().is_overriddable_and_mark(*fill, *m_print_config_ptr, object, region))
                        something_nonoverriddable = true;
                }
            }

            if (something_nonoverriddable || !m_print_config_ptr) {
            	if (extruder_override == 0)
                    append(layer_tools.extruders, fill_filaments);
                else if (! fill_filaments.empty())
            		layer_tools.extruders.emplace_back(extruder_override);
            }
            if (! fill_filaments.empty())
                layer_tools.has_object = true;
        }

        // Record mixed slot usage for this object at this layer.
        // All mixed slots are tracked (not just gradient) so that calc_slot_lh
        // can compute accurate layer heights even when a slot skips layers.
        if (!mixed_slots_1based.empty()) {
            size_t layer_idx = static_cast<size_t>(&layer_tools - m_layer_tools.data());
            std::set<unsigned int> seen;
            for (size_t ei = ext_snapshot; ei < layer_tools.extruders.size(); ++ei) {
                unsigned int ext_1based = layer_tools.extruders[ei];
                if (mixed_slots_1based.count(ext_1based) && seen.insert(ext_1based).second)
                    m_mixed_object_layers[ext_1based - 1][&object].push_back(layer_idx);
            }
        }

        // Per-part gradient: walk LayerRegions and record which (slot, ModelVolume) pairs
        // contributed to this layer. Only regions tagged by PrintApply.cpp's get_create_region
        // (i.e. gradient_volume_id().valid()) are considered, so this loop is a strict no-op
        // unless per_part_gradient is enabled for at least one slot AND the corresponding
        // ModelObject has >=2 model-part volumes using that slot. The per-object pass above is
        // unaffected — both run the same layer's data through orthogonal containers.
        if (!per_part_slots_1based.empty()) {
            size_t layer_idx = static_cast<size_t>(&layer_tools - m_layer_tools.data());
            std::set<std::pair<unsigned int, ObjectID>> vol_seen;
            for (const LayerRegion *layerm : layer->regions()) {
                if (layerm->slices.empty())
                    continue;
                const PrintRegion &region = layerm->region();
                ObjectID vol_id = region.gradient_volume_id();
                if (! vol_id.valid())
                    continue;
                const PrintRegionConfig &rcfg = region.config();
                // Orca splits BBS's three role slots into five; cover them all so a mixed
                // slot used by any role is tracked.
                const unsigned int role_slots[5] = {
                    static_cast<unsigned int>(rcfg.outer_wall_filament_id.value),
                    static_cast<unsigned int>(rcfg.inner_wall_filament_id.value),
                    static_cast<unsigned int>(rcfg.sparse_infill_filament_id.value),
                    static_cast<unsigned int>(rcfg.top_surface_filament_id.value),
                    static_cast<unsigned int>(rcfg.bottom_surface_filament_id.value),
                };
                for (unsigned int ext_1based : role_slots) {
                    if (ext_1based >= 1
                        && per_part_slots_1based.count(ext_1based)
                        && vol_seen.insert({ext_1based, vol_id}).second)
                        m_gradient_volume_layers[ext_1based - 1][{&object, vol_id}].push_back(layer_idx);
                }
            }
        }
        layerCount++;
    }

    sort_remove_duplicates(firstLayerExtruders);
    const_cast<PrintObject&>(object).object_first_layer_wall_extruders = firstLayerExtruders;
    const_cast<PrintObject&>(object).object_brim_filament = brim_filament;
    const_cast<PrintObject&>(object).object_brim_print_z  = brim_print_z;

    // A chosen brim filament prints the plate brim on the object's first layer.
    if (object.config().brim_filament_id.value > 0 && object.has_brim() && !object.print()->config().belt_printer.value &&
        !object.layers().empty())
        this->tools_for_layer(object.layers().front()->print_z).extruders.push_back(object.config().brim_filament_id.value);

    // Collect the support extruders.
    for (auto support_layer : object.support_layers()) {
        LayerTools   &layer_tools   = this->tools_for_layer(support_layer->print_z);
        ExtrusionRole role          = support_layer->support_fills.role();
        bool          has_support   = false;
        bool          has_interface = false;
        for (const ExtrusionEntity *ee : support_layer->support_fills.entities) {
            ExtrusionRole er = ee->role();
            if (er == erSupportMaterial || er == erSupportTransition) has_support = true;
            if (er == erSupportMaterialInterface) has_interface = true;
            if (has_support && has_interface) break;
        }
        unsigned int extruder_support   = object.config().support_filament.value;
        unsigned int extruder_interface = object.config().support_interface_filament.value;
        // Multi nozzle diameter: a merged support slab can only be extruded by the filament it was planned for.
        if (extruder_support == 0 && support_layer->planned_filament_id > 0)
            extruder_support = (unsigned int) support_layer->planned_filament_id;
        if (extruder_interface == 0 && support_layer->planned_interface_filament_id > 0)
            extruder_interface = (unsigned int) support_layer->planned_interface_filament_id;
        if (has_support) {
            if (extruder_support > 0 || !has_interface || extruder_interface == 0 || layer_tools.has_object)
                layer_tools.extruders.push_back(extruder_support);
            else {
                auto all_extruders     = object.print()->extruders();
                auto get_next_extruder = [&](int current_extruder, const std::vector<unsigned int> &extruders) {
                    std::vector<float> flush_matrix(
                        cast<float>(get_flush_volumes_matrix(object.print()->config().flush_volumes_matrix.values, 0, object.print()->config().nozzle_diameter.values.size())));
                    const unsigned int number_of_extruders = (unsigned int) (sqrt(flush_matrix.size()) + EPSILON);
                    // Extract purging volumes for each extruder pair:
                    std::vector<std::vector<float>> wipe_volumes;
                    for (unsigned int i = 0; i < number_of_extruders; ++i)
                        wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));
                    int   next_extruder = current_extruder;
                    float min_flush     = std::numeric_limits<float>::max();
                    for (auto extruder_id : extruders) {
                        if (object.print()->config().filament_soluble.get_at(extruder_id) || extruder_id == current_extruder) continue;
                        if (wipe_volumes[extruder_interface - 1][extruder_id] < min_flush) {
                            next_extruder = extruder_id;
                            min_flush     = wipe_volumes[extruder_interface - 1][extruder_id];
                        }
                    }
                    return next_extruder;
                };
                bool interface_not_for_body = object.config().support_interface_not_for_body;
                layer_tools.extruders.push_back(get_next_extruder(interface_not_for_body ? extruder_interface - 1 : -1, all_extruders) + 1);
            }
        }
        if (has_interface) layer_tools.extruders.push_back(extruder_interface);
        if (has_support || has_interface) {
            layer_tools.has_support = true;
            layer_tools.wiping_extrusions().is_support_overriddable_and_mark(role, object);
        }
    }

    // Belt brim apron bands own their layers outright: they print below the
    // object's first layer, so no object or support layer claims an extruder there
    // and process_layer() would bail out at "Nothing to extrude".  Claim the
    // object's outer wall filament, in the same raw 1-based domain the loops above
    // push.  Deliberately not layer_tools.has_object, which drives skirt marking
    // and wiping overrides.
    if (! object.belt_brim_prologue().empty()) {
        // 1-based, same domain the object/support pushes above use; reindexed to 0-based
        // with the rest of the list later.
        const unsigned int brim_filament = object.belt_brim_filament();
        for (const BeltBrimBand &band : object.belt_brim_prologue()) {
            if (band.fills.empty())
                continue;
            LayerTools &layer_tools = this->tools_for_layer(band.print_z);
            layer_tools.extruders.push_back(brim_filament);
        }
    }

    // Coincident brim bands (belt_brim_by_layer) print ON an object layer rather than
    // below it, but that layer can produce no InstanceVisit in process_layer - a
    // zero-extrusion lead-in slice with no coinciding support - and the band would then
    // be silently dropped.  Register the brim filament on every layer that carries a
    // coincident band, in the same 1-based domain as the prologue push above, so a brim
    // pass always exists there.
    if (object.has_belt_brim()) {
        const unsigned int brim_filament = object.belt_brim_filament();
        const auto        &by_layer      = object.belt_brim_by_layer();
        const size_t       n             = std::min(by_layer.size(), object.layers().size());
        for (size_t i = 0; i < n; ++ i) {
            if (by_layer[i].empty())
                continue;
            LayerTools &layer_tools = this->tools_for_layer(object.layers()[i]->print_z);
            layer_tools.extruders.push_back(brim_filament);
        }
    }

    for (auto& layer : m_layer_tools) {
        // Sort and remove duplicates
        sort_remove_duplicates(layer.extruders);

        // make sure that there are some tools for each object layer (e.g. tall wiping object will result in empty extruders vector)
        if (layer.extruders.empty() && layer.has_object)
            layer.extruders.emplace_back(0); // 0="dontcare" extruder - it will be taken care of in reorder_extruders
    }
}


LayerTools* ToolOrdering::layer_of_code(const CustomGCode::Item &code)
{
    auto it = std::lower_bound(m_layer_tools.begin(), m_layer_tools.end(), LayerTools(code.print_z - CustomGCode::SameLayerDistance));
    return it != m_layer_tools.end() ? &*it : nullptr;
}

std::vector<CustomGCode::Item> ToolOrdering::codes_on_layers(std::vector<CustomGCode::Item> codes)
{
    for (CustomGCode::Item &code : codes)
        if (code.position)
            if (const LayerTools *lt = this->layer_of_code(code))
                code.print_z = lt->print_z;
    std::stable_sort(codes.begin(), codes.end());
    return codes;
}

// Zero based filament that a change inside a layer switches to, with the fallback of custom_tool_changes().
static unsigned int in_layer_extruder(const CustomGCode::Item &code, const PrintConfig &config)
{
    return code.extruder > int(config.filament_diameter.size()) ? 0 : code.extruder - 1;
}

void ToolOrdering::collect_in_layer_extruders(const std::vector<CustomGCode::Item> &codes)
{
    const PrintConfig &config = *m_print_config_ptr;
    // A filament of its own for the prime tower prints on each of its layers.
    if (config.enable_prime_tower && config.wipe_tower_filament != 0)
        return;
    const auto is_mixed = [&config](unsigned int filament) {
        return filament < config.filament_is_mixed.size() && config.filament_is_mixed.values[filament];
    };
    for (const CustomGCode::Item &code : codes) {
        const bool  change_in_layer = code.type == CustomGCode::ToolChange && code.position && code.extruder > 0;
        LayerTools *lt = change_in_layer ? this->layer_of_code(code) : nullptr;
        if (lt == nullptr)
            continue;
        const unsigned int extruder = in_layer_extruder(code, config);
        if (lt->in_layer_extruders.empty()) {
            // Still 1 based here, and 0 stands for any filament.
            std::vector<unsigned int> extruders = lt->extruders;
            extruders.erase(std::remove(extruders.begin(), extruders.end(), 0), extruders.end());
            if (extruders.size() != 1 || is_mixed(extruders.front() - 1) || is_mixed(extruder) || extruder == extruders.front() - 1)
                continue;
            lt->in_layer_extruders = { extruders.front() - 1 };
            lt->extruders          = extruders;
        } else if (is_mixed(extruder) || extruder == lt->in_layer_extruders.back())
            continue;
        lt->in_layer_extruders.emplace_back(extruder);
        lt->extruders.emplace_back(extruder + 1);
        sort_remove_duplicates(lt->extruders);
    }
}

void ToolOrdering::enforce_in_layer_order()
{
    for (LayerTools &lt : m_layer_tools)
        if (! lt.in_layer_extruders.empty())
            lt.extruders = lt.in_layer_extruders;
}

void ToolOrdering::fill_wipe_tower_partitions(const PrintConfig &config, coordf_t object_bottom_z, coordf_t max_layer_height)
{
    if (m_layer_tools.empty())
        return;

    // Count the minimum number of tool changes per layer.
    size_t last_extruder = size_t(-1);
    for (LayerTools &lt : m_layer_tools) {
        lt.wipe_tower_partitions = lt.extruders.size();
        if (! lt.extruders.empty()) {
            if (last_extruder == size_t(-1) || last_extruder == lt.extruders.front())
                // The first extruder on this layer is equal to the current one, no need to do an initial tool change.
                -- lt.wipe_tower_partitions;
            last_extruder = lt.extruders.back();
        }
    }

    // Propagate the wipe tower partitions down to support the upper partitions by the lower partitions.
    for (int i = int(m_layer_tools.size()) - 2; i >= 0; -- i)
        m_layer_tools[i].wipe_tower_partitions = std::max(m_layer_tools[i + 1].wipe_tower_partitions, m_layer_tools[i].wipe_tower_partitions);


    int wrapping_layer_nums = config.wrapping_detection_layers;
    for (size_t i = 0; i < wrapping_layer_nums; ++i) {
        if (i >= m_layer_tools.size())
            break;
        LayerTools &lt    = m_layer_tools[i];
        lt.has_wipe_tower = config.enable_wrapping_detection;
    }

    //FIXME this is a hack to get the ball rolling.
    // The `print_z < object_bottom_z` clause reads "below the object" as "raft
    // gap".  On a belt printer that is wrong: the brim apron legitimately prints
    // below the object's first layer, and treating those layers as raft would put a
    // wipe tower at negative Z.  A belt printer never prints the classic
    // prime tower (Print::has_wipe_tower()), so simply drop the clause there.
    //
    // Gate on config.belt_printer, NOT on has_belt_brim: every layer below the
    // object bottom on a belt printer is legitimately a sub-object stream - brim
    // apron, belt support printed below Z0, or the object's own lead-in - and none of
    // them is ever raft, because Print::validate() rejects raft_layers>0 on a belt
    // printer outright.  Narrowing this to has_belt_brim would reclassify
    // belt-support-below-floor layers as raft on brim-less belt prints and reintroduce
    // the negative-Z wipe tower, so the broad belt_printer gate is correct.
    const bool belt_no_raft_gap = config.belt_printer.value;
    for (LayerTools &lt : m_layer_tools)
        lt.has_wipe_tower |= ((lt.has_object || lt.has_support) && (config.timelapse_type == TimelapseType::tlSmooth || lt.wipe_tower_partitions > 0))
            || (! belt_no_raft_gap && lt.print_z < object_bottom_z + EPSILON);

    // Test for a raft, insert additional wipe tower layer to fill in the raft separation gap.
    // Skipped on belt printers for the same reason as the clause above: layers
    // below the object are brim apron, not raft.
    for (size_t i = 0; ! belt_no_raft_gap && i + 1 < m_layer_tools.size(); ++ i) {
        const LayerTools &lt      = m_layer_tools[i];
        const LayerTools &lt_next = m_layer_tools[i + 1];
        if (lt.print_z < object_bottom_z + EPSILON && lt_next.print_z >= object_bottom_z + EPSILON) {
            // lt is the last raft layer. Find the 1st object layer.
            size_t j = i + 1;
            for (; j < m_layer_tools.size() && ! m_layer_tools[j].has_wipe_tower; ++ j);
            if (j < m_layer_tools.size()) {
                const LayerTools &lt_object = m_layer_tools[j];
                coordf_t gap = lt_object.print_z - lt.print_z;
                assert(gap > 0.f);
                if (gap > max_layer_height + EPSILON) {
                    // Insert one additional wipe tower layer between lh.print_z and lt_object.print_z.
                    LayerTools lt_new(0.5f * (lt.print_z + lt_object.print_z));
                    // Find the 1st layer above lt_new.
                    for (j = i + 1; j < m_layer_tools.size() && m_layer_tools[j].print_z < lt_new.print_z - EPSILON; ++ j);
                    if (std::abs(m_layer_tools[j].print_z - lt_new.print_z) < EPSILON) {
						m_layer_tools[j].has_wipe_tower = true;
					} else {
						LayerTools &lt_extra = *m_layer_tools.insert(m_layer_tools.begin() + j, lt_new);
                        //LayerTools &lt_prev  = m_layer_tools[j];
                        LayerTools &lt_next  = m_layer_tools[j + 1];
                        assert(! m_layer_tools[j - 1].extruders.empty() && ! lt_next.extruders.empty());
                        // FIXME: Following assert tripped when running combine_infill.t. I decided to comment it out for now.
                        // If it is a bug, it's likely not critical, because this code is unchanged for a long time. It might
                        // still be worth looking into it more and decide if it is a bug or an obsolete assert.
                        //assert(lt_prev.extruders.back() == lt_next.extruders.front());
                        lt_extra.has_wipe_tower = true;
                        lt_extra.extruders.push_back(lt_next.extruders.front());
                        lt_extra.wipe_tower_partitions = lt_next.wipe_tower_partitions;
                    }
                }
            }
            break;
        }
    }

    // Ensure wipe tower vertical continuity:
    //
    // (1) Any existing LayerTools sandwiched between two has_wipe_tower layers must itself be a
    //     wipe-tower layer. The LayerTools entry already exists, but it has neither object nor
    //     support geometry (has_object == false && has_support == false), so the marking pass
    //     above leaves has_wipe_tower == false. Happens e.g. when one object is fully floating
    //     above another and the support_top_z_distance / support_bottom_z_distance gap leaves an
    //     interior layer with no object and no support (e.g. B top z=20.4, A first layer z=20.8,
    //     the z=20.6 LayerTools entry exists but stays unmarked).
    //
    // (2) When two adjacent has_wipe_tower layers are farther apart than max_layer_height and no
    //     LayerTools entry exists between them, insert virtual wipe-tower-only layers to bridge
    //     the gap. Happens with raft: BambuStudio's raft contact layer can be thicker than
    //     max_layer_height (e.g. raft base top z=0.2, raft contact top z=0.5 — gap 0.3 > 0.28),
    //     and there is no LayerTools entry between those two z values.
    //
    // wipe_tower_partitions has already been max-propagated downward above, so partition counts
    // on the filled-in / inserted layers stay consistent.
    {
        int first_wt_idx = -1;
        int last_wt_idx  = -1;
        for (int i = 0; i < (int)m_layer_tools.size(); ++i)
            if (m_layer_tools[i].has_wipe_tower) {
                if (first_wt_idx < 0) first_wt_idx = i;
                last_wt_idx = i;
            }
        // On the fine grid some layers print no model or support. For independent
        // columns the shell tool alone can carry these layers. Seeding the previous
        // model tool as well makes cyclic order purge it again on every empty step.
        const int shell = config.wipe_tower_filament.value;
        bool independent_shell = false;
        if (shell > 0 && size_t(shell) <= config.filament_diameter.size() && config.enable_prime_tower &&
            !config.single_extruder_multi_material && !belt_no_raft_gap && has_extruder_layer_heights(config) &&
            m_print && m_print->wipe_tower_type() == WipeTowerType::Type2) {
            const double fallback = m_print->default_object_config().layer_height.value;
            const double shell_height = extruder_layer_height_for_filament(config, unsigned(shell), fallback);
            independent_shell = std::any_of(m_layer_tools.begin(), m_layer_tools.end(), [&](const LayerTools &layer) {
                return std::any_of(layer.extruders.begin(), layer.extruders.end(), [&](unsigned id) {
                    return std::abs(extruder_layer_height_for_filament(config, id + 1, fallback) - shell_height) > 1e-3;
                });
            });
        }
        for (int i = first_wt_idx + 1; i < last_wt_idx; ++i) {
            LayerTools &lt = m_layer_tools[i];
            lt.has_wipe_tower = true;
            // GCode::process_layer emits wipe-tower G-code inside `for (extruder_id : layer_tools.extruders)`.
            // An empty extruders vector here would silently skip wipe tower output, leaving the tower
            // physically floating. Seed from the nearest non-empty neighbor so the loop actually runs.
            // Multi-diameter mode: as in Bambu Studio this also makes every empty grid layer between the first
            // and the last tower layer a layer change. The first tower layer is seeded by seed_tower_layers().
            if (lt.extruders.empty()) {
                if (independent_shell && lt.wipe_tower_partitions > 0) {
                    lt.extruders.push_back(unsigned(shell - 1));
                    continue;
                }
                unsigned int seed_extruder = 0;
                bool         found_seed    = false;
                for (int j = i - 1; j >= 0; --j)
                    if (!m_layer_tools[j].extruders.empty()) {
                        seed_extruder = m_layer_tools[j].extruders.back();
                        found_seed = true;
                        break;
                    }
                if (!found_seed)
                    for (int j = i + 1; j < (int)m_layer_tools.size(); ++j)
                        if (!m_layer_tools[j].extruders.empty()) {
                            seed_extruder = m_layer_tools[j].extruders.front();
                            found_seed = true;
                            break;
                        }
                if (found_seed)
                    lt.extruders.push_back(seed_extruder);
            }
        }

        // Walk adjacent has_wipe_tower pairs and split oversized gaps. Re-evaluate the same i
        // after each insertion so very large gaps get split into multiple layers.
        for (int i = 0; i + 1 < (int)m_layer_tools.size(); ) {
            LayerTools &lt      = m_layer_tools[i];
            LayerTools &lt_next = m_layer_tools[i + 1];
            if (!lt.has_wipe_tower || !lt_next.has_wipe_tower) {
                ++i;
                continue;
            }
            coordf_t gap = lt_next.print_z - lt.print_z;
            if (gap <= max_layer_height + EPSILON) {
                ++i;
                continue;
            }
            LayerTools lt_new(0.5 * (lt.print_z + lt_next.print_z));
            lt_new.has_wipe_tower = true;
            if (!lt_next.extruders.empty())
                lt_new.extruders.push_back(lt_next.extruders.front());
            else if (!lt.extruders.empty())
                lt_new.extruders.push_back(lt.extruders.back());
            lt_new.wipe_tower_partitions = lt_next.wipe_tower_partitions;
            m_layer_tools.insert(m_layer_tools.begin() + i + 1, lt_new);
        }
    }

    // If the model contains empty layers (such as https://github.com/prusa3d/Slic3r/issues/1266), there might be layers
    // that were not marked as has_wipe_tower, even when they should have been. This produces a crash with soluble supports
    // and maybe other problems. We will therefore go through layer_tools and detect and fix this.
    // So, if there is a non-object layer starting with different extruder than the last one ended with (or containing more than one extruder),
    // we'll mark it with has_wipe tower.
    for (unsigned int i=0; i+1<m_layer_tools.size(); ++i) {
        LayerTools& lt = m_layer_tools[i];
        LayerTools& lt_next = m_layer_tools[i+1];
        if (lt.extruders.empty() || lt_next.extruders.empty())
            break;
        if (!lt_next.has_wipe_tower && (lt_next.extruders.front() != lt.extruders.back() || lt_next.extruders.size() > 1))
            lt_next.has_wipe_tower = true;
        // We should also check that the next wipe tower layer is no further than max_layer_height:
        unsigned int j = i+1;
        double last_wipe_tower_print_z = lt_next.print_z;
        while (++j < m_layer_tools.size()-1 && !m_layer_tools[j].has_wipe_tower)
            if (m_layer_tools[j+1].print_z - last_wipe_tower_print_z > max_layer_height + EPSILON) {
                if (!config.enable_wrapping_detection)
                    m_layer_tools[j].has_wipe_tower = true;
                last_wipe_tower_print_z = m_layer_tools[j].print_z;
            }
    }

    // Calculate the wipe_tower_layer_height values. Precise Z height ends each object at its exact
    // top, so another object's layers can sit above these by less than the printer's minimum layer
    // height. A tower layer that thin cannot be printed, and a purge sized for it runs up to hundreds
    // of mm long, so it joins the tower layer below. EPSILON keeps layers sliced at exactly the
    // printer's minimum height apart when their sums round down.
    // A multi-diameter tower combines grid steps into slabs itself. Keep a result slot
    // per step, including those thinner than the minimum height of every nozzle.
    const bool   allow_joins = !config.multi_nozzle_diameter_mode.value;
    const double min_tower_layer_height = allow_joins ? calc_min_layer_height(config) : 0.;
    // A compacted tower folds a skipped layer into the next one (fold_skipped_wipe_tower_layers()), so a sliver above it need not join it.
    const bool   tower_compacted         = wipe_tower_sparse_layers_skipped(config);
    coordf_t     printed_tower_z_last    = -1.; // the last tower layer after the first that changes tools
    coordf_t     wipe_tower_print_z_last = 0.;
    // The layer that finishes the current tower layer, and whether any layer of it changes tools.
    LayerTools  *tower_layer_end         = nullptr;
    bool         tower_layer_changes     = false;
    unsigned int current_extruder        = (unsigned int) -1;
    for (LayerTools &lt : m_layer_tools) {
        lt.wipe_tower_layer_ends = true;
        // The G-code takes one tower result per tool change, so a layer that changes tools always
        // takes one; a layer that does not takes one only when it finishes the tower layer.
        const bool first_tools = current_extruder == (unsigned int) -1;
        const bool changes = ! lt.extruders.empty() &&
            (first_tools || lt.extruders.size() > 1 || lt.extruders.front() != current_extruder);
        if (! lt.extruders.empty())
            current_extruder = lt.extruders.back();
        if (! lt.has_wipe_tower)
            continue;
        // Only a layer that prints joins, so the tower layer is always finished by a printing layer.
        // Folding can recover thickness, but cannot separate Zs that the planners treat as one.
        const bool same_layer = !WipeTower::starts_new_layer(float(wipe_tower_print_z_last), float(lt.print_z));
        const bool too_thin = lt.print_z - wipe_tower_print_z_last + EPSILON < min_tower_layer_height;
        const bool folds = tower_compacted && printed_tower_z_last >= 0. && lt.print_z - printed_tower_z_last + EPSILON >= min_tower_layer_height;
        if (allow_joins && tower_layer_end != nullptr && !lt.extruders.empty() && (same_layer || (too_thin && !folds))) {
            lt.wipe_tower_print_z      = tower_layer_end->wipe_tower_print_z;
            lt.wipe_tower_layer_height = tower_layer_end->wipe_tower_layer_height;
            // The finish rides on the last tool change of the joined layers, as it does on its own
            // layer: one that takes over after the last result is gone has nothing left to print.
            if (changes || ! tower_layer_changes) {
                tower_layer_end->wipe_tower_layer_ends = false;
                tower_layer_end                        = &lt;
            } else
                lt.wipe_tower_layer_ends = false;
            tower_layer_changes |= changes;
        } else {
            lt.wipe_tower_print_z      = lt.print_z;
            lt.wipe_tower_layer_height = lt.print_z - wipe_tower_print_z_last;
            wipe_tower_print_z_last    = lt.print_z;
            tower_layer_end            = &lt;
            tower_layer_changes        = changes;
        }
        if (changes && ! first_tools)
            printed_tower_z_last = lt.wipe_tower_print_z;
    }
}

void ToolOrdering::seed_tower_layers(const std::vector<int> &filaments)
{
    size_t slot = 0;
    for (LayerTools &lt : m_layer_tools) {
        if (! lt.has_wipe_tower || lt.joins_wipe_tower_layer_below())
            continue;
        if (slot >= filaments.size())
            break;
        if (lt.extruders.empty() && filaments[slot] >= 0)
            lt.extruders.push_back((unsigned int) filaments[slot]);
        ++ slot;
    }
}

void ToolOrdering::collect_extruder_statistics(bool prime_multi_material)
{
    m_first_printing_extruder = (unsigned int)-1;
    for (const auto &lt : m_layer_tools)
        if (! lt.extruders.empty()) {
            m_first_printing_extruder = lt.extruders.front();
            break;
        }

    m_last_printing_extruder = (unsigned int)-1;
    for (auto lt_it = m_layer_tools.rbegin(); lt_it != m_layer_tools.rend(); ++ lt_it)
        if (! lt_it->extruders.empty()) {
            m_last_printing_extruder = lt_it->extruders.back();
            break;
        }

    m_all_printing_extruders.clear();
    for (const auto &lt : m_layer_tools) {
        append(m_all_printing_extruders, lt.extruders);
        sort_remove_duplicates(m_all_printing_extruders);
    }

    m_last_layer_per_extruder.clear();
    for (const LayerTools& lt : m_layer_tools) {
        for (unsigned int ext : lt.extruders) {
            m_last_layer_per_extruder[ext] = lt.print_z;
        }
    }

    if (prime_multi_material && ! m_all_printing_extruders.empty()) {
        // Reorder m_all_printing_extruders in the sequence they will be primed, the last one will be m_first_printing_extruder.
        // Then set m_first_printing_extruder to the 1st extruder primed.
        m_all_printing_extruders.erase(
            std::remove_if(m_all_printing_extruders.begin(), m_all_printing_extruders.end(),
                [ this ](const unsigned int eid) { return eid == m_first_printing_extruder; }),
            m_all_printing_extruders.end());
        m_all_printing_extruders.emplace_back(m_first_printing_extruder);
        m_first_printing_extruder = m_all_printing_extruders.front();
    }
}

void ToolOrdering::cal_most_used_extruder(const PrintConfig &config)
{
    // record
    std::vector<int> extruder_count;
    extruder_count.resize(config.nozzle_diameter.size(), 0);
    for (LayerTools &layer_tools : m_layer_tools) {
        std::vector<unsigned int> filaments = layer_tools.extruders;
        std::set<int> layer_extruder_count;
        //count once only
        for (unsigned int &filament : filaments) {
            layer_extruder_count.insert(config.filament_map.values[filament] - 1);
        }

        //record
        for (int extruder_id : layer_extruder_count) {
            extruder_count[extruder_id]++;
        }
    }

    // set key for most used extruder
    // count most used extruder
    most_used_extruder = 0;
    for (int extruder_id = 1; extruder_id < extruder_count.size(); extruder_id++) {
        if (extruder_count[extruder_id] >= extruder_count[most_used_extruder])
            most_used_extruder = extruder_id;
    }
}

float ToolOrdering::cal_max_additional_fan(const PrintConfig &config)
{
    std::set<unsigned int> used_filaments;
    for (const LayerTools &layer_tools : m_layer_tools)
        used_filaments.insert(layer_tools.extruders.begin(), layer_tools.extruders.end());
    if (used_filaments.empty())
        return 0;

    // Orca: additional_cooling_fan_speed can hold one value per extruder variant a filament prints with;
    // filament_self_index maps such a column to its filament.
    const std::vector<int> &self_index = config.filament_self_index.values;
    const size_t columns = std::max(config.additional_cooling_fan_speed.size(), size_t(*used_filaments.rbegin()) + 1);
    float max_fan = 0;
    for (size_t column = 0; column < columns; ++column) {
        const unsigned int filament_id = self_index.size() == columns ? self_index[column] - 1 : column;
        if (used_filaments.count(filament_id) && max_fan < config.additional_cooling_fan_speed.get_at(column))
            max_fan = config.additional_cooling_fan_speed.get_at(column);
    }
    return max_fan;
}


//BBS: find first non support filament
bool ToolOrdering::cal_non_support_filaments(const PrintConfig &config,
                                                         unsigned int &     first_non_support_filament,
                                                         std::vector<int> & initial_non_support_filaments,
                                                         std::vector<int> & initial_filaments)
{
    int find_count = 0;
    int find_first_filaments_count = 0;
    bool has_non_support = has_non_support_filament(config);
    // The selector can move a filament between extruders per layer; resolve the extruder from
    // the published result then, so the first filament attributed to an extruder is one it
    // actually prints there. Static results keep the cross-layer filament_map arithmetic.
    const bool use_dynamic_map = m_nozzle_group_result.is_support_dynamic_nozzle_map() && m_nozzle_group_result.get_layer_count() > 0;
    auto extruder_for_filament = [&](unsigned int filament, size_t layer_idx) -> int {
        if (use_dynamic_map)
            return m_nozzle_group_result.get_extruder_id(static_cast<int>(filament), static_cast<int>(layer_idx));
        return config.filament_map.values[filament] - 1;
    };
    for (size_t layer_idx = 0; layer_idx < m_layer_tools.size(); ++layer_idx) {
        for (const unsigned int &filament : m_layer_tools[layer_idx].extruders) {
            //check first filament
            if (!config.filament_map.values.empty()) {
                const int extruder_id = extruder_for_filament(filament, layer_idx);
                if (extruder_id >= 0 && extruder_id < static_cast<int>(initial_filaments.size()) && initial_filaments[extruder_id] == -1) {
                    initial_filaments[extruder_id] = filament;
                    find_first_filaments_count++;
                }
            }

            if (has_non_support) {
                // check first non support filaments
                if (config.filament_is_support.get_at(filament))
                    continue;

                if (first_non_support_filament == (unsigned int) -1) first_non_support_filament = filament;

                // params missing, add protection
                // filament map missing means single nozzle, no need to set initial_non_support_filaments
                if (config.filament_map.values.empty())
                    return true;

                const int extruder_id = extruder_for_filament(filament, layer_idx);
                if (extruder_id >= 0 && extruder_id < static_cast<int>(initial_non_support_filaments.size()) && initial_non_support_filaments[extruder_id] == -1) {
                    initial_non_support_filaments[extruder_id] = filament;
                    find_count++;
                }

                if (find_count == initial_non_support_filaments.size())
                    return true;
            } else if (find_first_filaments_count == initial_filaments.size() || config.filament_map.values.empty()){
                    return false;
            }

        }
    }

    return false;
}

bool ToolOrdering::has_non_support_filament(const PrintConfig &config) {
    for (const unsigned int &filament : m_all_printing_extruders) {
        if (!config.filament_is_support.get_at(filament)) {
            return true;
        }
    }

    return false;
}

std::set<std::pair<std::vector<unsigned int>, std::vector<unsigned int>>> generate_combinations(const std::vector<unsigned int> &extruders)
{
    int                                                                       n = extruders.size();
    std::vector<bool>                                                         flags(n);
    std::set<std::pair<std::vector<unsigned int>, std::vector<unsigned int>>> unique_combinations;

    if (extruders.empty())
        return unique_combinations;

    for (int i = 1; i <= n / 2; ++i) {
        std::fill(flags.begin(), flags.begin() + i, true);
        std::fill(flags.begin() + i, flags.end(), false);

        do {
            std::vector<unsigned int> group1, group2;
            for (int j = 0; j < n; ++j) {
                if (flags[j]) {
                    group1.push_back(extruders[j]);
                } else {
                    group2.push_back(extruders[j]);
                }
            }

            if (group1.size() > group2.size()) { std::swap(group1, group2); }

            unique_combinations.insert({group1, group2});

        } while (std::prev_permutation(flags.begin(), flags.end()));
    }

    return unique_combinations;
}

float get_flush_volume(const std::vector<int> &filament_maps, const std::vector<unsigned int> &extruders, const std::vector<FlushMatrix> &matrix, size_t nozzle_nums)
{
    std::vector<std::vector<unsigned int>> nozzle_filaments;
    nozzle_filaments.resize(nozzle_nums);

    for (unsigned int filament_id : extruders) {
        nozzle_filaments[filament_maps[filament_id]].emplace_back(filament_id);
    }

    float flush_volume = 0;
    for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
        for (size_t i = 0; i + 1 < nozzle_filaments[nozzle_id].size(); ++i) {
            flush_volume += matrix[nozzle_id][nozzle_filaments[nozzle_id][i]][nozzle_filaments[nozzle_id][i+1]];
        }
    }

    return flush_volume;
}

// Forward declaration — the single-nozzle-per-extruder nozzle list (defined below).
static std::vector<MultiNozzleUtils::NozzleInfo> build_default_nozzle_list(const PrintConfig &print_config, size_t extruder_nums);

// Best-effort readers for the multi-nozzle dev config keys. These are registered in the ConfigDef
// but not (yet) static PrintConfig members, so the slicing PrintConfig reads them as inert defaults,
// which keeps the auto grouping path bit-exact (all these degrade to the flush-only case).
static bool cfg_bool(const ConfigBase& c, const char* key, bool def)
{
    if (auto* o = c.option<ConfigOptionBool>(key)) return o->value;
    return def;
}
static double cfg_float(const ConfigBase& c, const char* key, double def)
{
    if (auto* o = c.option<ConfigOptionFloat>(key)) return o->value;
    return def;
}

// Prepare per-extruder flush matrices. The prime_volume_mode==pvmFast branch: Default reads
// flush_multiplier, Fast reads flush_multiplier_fast.
// A user may pin just the filaments whose otherwise interchangeable slots need different layer schedules.
// Empty entries (-1) stay automatic. Check explicit choices against the physical
// rack before automatic grouping can add virtual nozzles for excess filaments.
static bool validate_rack_assignments(const PrintConfig &config, const std::vector<MultiNozzleUtils::NozzleInfo> &nozzles,
                                      const std::vector<unsigned int> &used)
{
    const auto &map = config.filament_nozzle_map.values;
    bool complete = true;
    for (unsigned int filament : used) {
        if (filament >= map.size() || map[filament] < 0) {
            complete = false;
            continue;
        }
        const size_t slot = size_t(map[filament]);
        if (slot >= nozzles.size() || !nozzles[slot].installed)
            throw SlicingError(_L("The selected nozzle is not installed."));
        if (filament >= config.filament_diameter_map.size() || filament >= config.filament_volume_map.size() ||
            !MultiNozzleUtils::same_nozzle_diameter(nozzles[slot].diameter, config.filament_diameter_map.values[filament]) ||
            int(nozzles[slot].volume_type) != config.filament_volume_map.values[filament])
            throw SlicingError(_L("The selected nozzle does not match the filament diameter and flow type."));
    }
    return complete;
}

// Bambu Studio (build_manual_nozzle_map, manual grouping of a rack printer with an AMS-fed nozzle): the filaments of the
// AMS group, the ones whose filament_nozzle_map entry is the AMS slot, print with the AMS-fed nozzle when it can lay
// their flow and diameter. Every other filament takes a compatible fixed nozzle of its own, or a virtual nozzle appended
// to the list when none is left. Empty when an AMS filament is selected for another diameter than the AMS-fed nozzle.
static std::vector<int> build_manual_nozzle_map(const PrintConfig &print_config, std::vector<MultiNozzleUtils::NozzleInfo> &nozzle_list,
                                                const std::vector<unsigned int> &used_filaments, int ams_nozzle_idx, size_t filament_nums,
                                                bool multi_diameter)
{
    std::vector<int>                fnmap(filament_nums, ams_nozzle_idx >= 0 ? ams_nozzle_idx : 0);
    const auto                     &ufnm  = print_config.filament_nozzle_map.values;
    const auto                     &fvmap = print_config.filament_volume_map.values;
    // Orca reads the nozzle diameter selected for a filament in multi-diameter mode only; with one diameter for the
    // whole print every nozzle of another diameter is marked as not installed.
    const std::vector<std::string>  no_diameters;
    const auto                     &selected_diameters = multi_diameter ? print_config.filament_diameter_map.values : no_diameters;

    const bool has_tpu285 = std::any_of(nozzle_list.begin(), nozzle_list.end(),
                                       [](const auto &nozzle) { return nozzle.volume_type == nvtTPU285; });
    auto in_ams_group = [&](unsigned int f) { return ams_nozzle_idx >= 0 && f < ufnm.size() && ufnm[f] == ams_nozzle_idx; };

    std::set<int>     used_fixed;
    const std::string virtual_diameter = print_config.nozzle_diameter.values.empty() ? std::string() :
                                                                                         format_diameter_to_str(print_config.nozzle_diameter.values.front());
    for (unsigned int f : used_filaments) {
        int req_vol = f < fvmap.size() ? fvmap[f] : int(nvtStandard);
        if (req_vol < 0 || req_vol > int(nvtMaxNozzleVolumeType))
            req_vol = int(nvtStandard);

        // A Hybrid flow choice leaves the type open, but the filament still needs the right path.
        auto compatible = [&](NozzleVolumeType type) {
            if (has_tpu285 && f < print_config.filament_diameter.size() &&
                !FilamentGroupUtils::filament_diameter_matches_nozzle_volume(float(print_config.filament_diameter.get_at(f)), type))
                return false;
            return type == nvtHybrid || req_vol == nvtHybrid || type == req_vol;
        };

        // The AMS-fed nozzle keeps a filament only when it can print its flow.
        const bool ams_flow_ok = ams_nozzle_idx >= 0 && ams_nozzle_idx < int(nozzle_list.size()) &&
                                 compatible(nozzle_list[ams_nozzle_idx].volume_type);
        if (in_ams_group(f) && ams_flow_ok) {
            if (f < selected_diameters.size() && !selected_diameters[f].empty() && !MultiNozzleUtils::same_nozzle_diameter(nozzle_list[ams_nozzle_idx].diameter, selected_diameters[f]))
                return {};
            fnmap[f] = ams_nozzle_idx;
            continue;
        }

        int chosen = -1;
        for (const auto &n : nozzle_list) {
            if (!n.installed || n.group_id == ams_nozzle_idx || used_fixed.count(n.group_id))
                continue;
            if (f < selected_diameters.size() && !selected_diameters[f].empty() && !MultiNozzleUtils::same_nozzle_diameter(n.diameter, selected_diameters[f]))
                continue;
            if (compatible(n.volume_type)) {
                chosen = n.group_id;
                break;
            }
        }
        if (chosen < 0) {
            MultiNozzleUtils::NozzleInfo virtual_nozzle;
            virtual_nozzle.diameter    = f < selected_diameters.size() && !selected_diameters[f].empty() ? selected_diameters[f] : virtual_diameter;
            virtual_nozzle.volume_type = NozzleVolumeType(req_vol);
            if (has_tpu285 && req_vol == nvtHybrid) {
                // A virtual hotend must still use a physical flow type that can feed this filament.
                const auto source = std::find_if(nozzle_list.begin(), nozzle_list.end(), [&](const auto &nozzle) {
                    return nozzle.installed && compatible(nozzle.volume_type) &&
                           MultiNozzleUtils::same_nozzle_diameter(nozzle.diameter, virtual_nozzle.diameter);
                });
                if (source == nozzle_list.end())
                    return {};
                virtual_nozzle.volume_type = source->volume_type;
            }
            virtual_nozzle.extruder_id = 0;
            virtual_nozzle.group_id    = int(nozzle_list.size());
            virtual_nozzle.installed   = true;
            chosen                     = virtual_nozzle.group_id;
            nozzle_list.emplace_back(std::move(virtual_nozzle));
        }
        used_fixed.insert(chosen);
        fnmap[f] = chosen;
    }
    return fnmap;
}

// Manual grouping of a rack printer, as Bambu Studio (build_manual_map_or_throw): the nozzles of the rack by slot, the
// AMS-fed nozzle included. ams_nozzle_idx is the AMS slot, or -1 when no AMS is connected or no usable nozzle sits in
// its slot: every filament then takes a fixed nozzle of its own. Empty when the printer is not a rack printer or has no
// nozzle inventory; the grouping then stays Orca's.
static std::vector<MultiNozzleUtils::NozzleInfo> rack_manual_nozzle_list(const Print &print, int &ams_nozzle_idx)
{
    ams_nozzle_idx = -1;
    const PrintConfig &print_config = print.config();
    if (!print_config.handle_hotend_as_extruder.value)
        return {};
    const auto *diameters = print.full_print_config().option<ConfigOptionFloats>("extruder_nozzle_diameter");
    const auto *types     = print.full_print_config().option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type");
    if (diameters == nullptr || types == nullptr || diameters->empty() || diameters->size() != types->size())
        return {};
    std::vector<MultiNozzleUtils::NozzleInfo> nozzles = MultiNozzleUtils::build_nozzle_list(*print.topology());
    // With one diameter for the whole print, a nozzle of another diameter prints nothing.
    if (!multi_nozzle_diameter_mode_enabled(print.full_print_config()) && !print_config.nozzle_diameter.values.empty()) {
        const std::string active = format_diameter_to_str(print_config.nozzle_diameter.values.front());
        for (auto &nozzle : nozzles)
            if (nozzle.diameter != active)
                nozzle.installed = false;
    }
    const int ams_idx = get_effective_ams_nozzle_idx(print.full_print_config());
    if (ams_idx >= 0 && ams_idx < int(nozzles.size()) && nozzles[ams_idx].installed)
        ams_nozzle_idx = ams_idx;
    return nozzles;
}

static std::vector<FlushMatrix> prepare_flush_matrices(const PrintConfig& print_config)
{
    size_t extruder_nums = print_config.nozzle_diameter.values.size();
    size_t filament_nums = print_config.filament_colour.values.size();
    std::vector<FlushMatrix> nozzle_flush_mtx;
    for (size_t nozzle_id = 0; nozzle_id < extruder_nums; ++nozzle_id) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(print_config.flush_volumes_matrix.values, nozzle_id, extruder_nums)));
        std::vector<std::vector<float>> wipe_volumes;
        for (unsigned int i = 0; i < filament_nums; ++i)
            wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * filament_nums, flush_matrix.begin() + (i + 1) * filament_nums));
        nozzle_flush_mtx.emplace_back(wipe_volumes);
    }

    // Fast purge mode uses flush_multiplier_fast; Default is inert.
    auto flush_multiplies = (print_config.prime_volume_mode == PrimeVolumeMode::pvmFast) ? print_config.flush_multiplier_fast.values
                                                                                         : print_config.flush_multiplier.values;
    flush_multiplies.resize(extruder_nums, 1);
    for (size_t nozzle_id = 0; nozzle_id < extruder_nums; ++nozzle_id) {
        for (auto& vec : nozzle_flush_mtx[nozzle_id]) {
            for (auto& v : vec)
                v *= flush_multiplies[nozzle_id];
        }
    }
    return nozzle_flush_mtx;
}

static std::vector<FilamentUsageType> get_filament_usage_types(const Print& print)
{
    // Grouping sees the physical filaments of a mixed slot, never the slot.
    const auto& is_mixed  = print.config().filament_is_mixed.values;
    const auto& comp_strs = print.config().filament_mixed_components.values;
    std::set<int> model_filaments, support_filaments;
    for (const PrintObject* obj : print.objects()) {
        for (unsigned int f : expand_mixed_filaments(obj->object_extruders(), is_mixed, comp_strs))
            model_filaments.insert((int)f);
        for (int f : expand_mixed_filament_ids({obj->config().support_filament.value, obj->config().support_interface_filament.value},
                                               print.config()))
            support_filaments.insert(f - 1);
    }

    std::vector<FilamentUsageType> usage_types;
    for (int idx = 0; idx < (int)print.config().filament_colour.values.size(); ++idx) {
        const bool is_model   = model_filaments.count(idx) > 0;
        const bool is_support = support_filaments.count(idx) > 0;
        usage_types.push_back(is_model && is_support ? FilamentUsageType::Hybrid
                              : is_support             ? FilamentUsageType::SupportOnly
                                                       : FilamentUsageType::ModelOnly);
    }
    return usage_types;
}

// Build the nozzle-centric FilamentGroupContext.
// Orca deviations:
//   * no print->get_filament_print_time() → speed_info.filament_print_time empty (TimeEvaluator → 0);
//   * the fmmAutoForQuality and Bowden-PA-calibration limit blocks are omitted (Orca has no
//     fmmAutoForQuality mode and no Calib_Params::has_bowden_extruder).
static FilamentGroupContext build_filament_group_context(
    const Print*                                     print,
    const std::vector<std::vector<unsigned int>>&    layer_filaments,
    const std::vector<std::set<int>>&                physical_unprintables,
    const std::vector<std::set<int>>&                geometric_unprintables,
    const std::map<int, std::set<NozzleVolumeType>>& unprintable_volumes,
    FilamentMapMode                                  mode,
    const std::unordered_map<int, int>&              nozzle_status)
{
    using namespace FilamentGroupUtils;

    FilamentGroupContext context;

    const auto&  print_config  = print->config();
    const std::shared_ptr<const MachineTopology> topology_ptr = print->topology();
    const MachineTopology&                       topology     = *topology_ptr;
    const size_t filament_nums = print_config.filament_colour.values.size();
    const size_t extruder_nums = topology.tools.size();
    bool         has_multiple_nozzle = topology.has_nozzle_rack();

    auto nozzle_flush_mtx = prepare_flush_matrices(print_config);

    std::vector<std::set<int>> ext_unprintable_filaments;
    collect_unprintable_limits(physical_unprintables, geometric_unprintables, extruder_nums, ext_unprintable_filaments);

    bool ignore_ext_filament = false;
    // The GUI sets has_filament_switcher in the project config, which the static PrintConfig lacks.
    const bool has_filament_switcher = cfg_bool(print->full_print_config(), "has_filament_switcher", false);
    std::vector<int> group_size = print->reports_capabilities() ? reported_tool_capacities(topology) :
                                                                  bambu_tool_capacities(topology, has_filament_switcher, int(filament_nums));

    std::vector<bool> prefer_non_model_filament(extruder_nums, false);
    for (size_t idx = 0; idx < extruder_nums; ++idx)
        prefer_non_model_filament[idx] = topology.tools[idx].bowden;

    auto machine_filament_info = build_machine_filaments(print->get_extruder_filament_info(), extruder_nums, ignore_ext_filament);

    // The grouping code walks filament_ids and indexes filament_info by the same position.
    std::vector<std::string> filament_ids = print_config.filament_ids.values;
    if (filament_ids.size() > filament_nums)
        filament_ids.resize(filament_nums);

    FGMode fg_mode = mode == FilamentMapMode::fmmAutoForMatch ? FGMode::MatchMode : FGMode::FlushMode;
    context.model_info.flush_matrix          = std::move(nozzle_flush_mtx);
    context.model_info.unprintable_filaments = ext_unprintable_filaments;
    context.model_info.layer_filaments       = layer_filaments;
    context.model_info.filament_ids          = filament_ids;
    context.model_info.unprintable_volumes   = unprintable_volumes;

    // Consumers index filament_info by filament id, so it must span the filament count: a partial
    // or legacy config can leave any of these arrays short, and get_at clamps.
    const std::vector<FilamentUsageType> usage_types = get_filament_usage_types(*print);
    context.model_info.filament_info.reserve(filament_nums);
    for (size_t idx = 0; idx < filament_nums; ++idx) {
        FilamentGroupUtils::FilamentInfo info;
        info.color      = print_config.filament_colour.get_at(idx);
        info.type       = print_config.filament_type.get_at(idx);
        info.is_support = print_config.filament_is_support.get_at(idx);
        if (idx < print_config.filament_diameter.size())
            info.diameter = float(print_config.filament_diameter.get_at(idx));
        info.usage_type = usage_types[idx];
        context.model_info.filament_info.emplace_back(std::move(info));
    }

    context.speed_info.group_with_time     = cfg_bool(print_config, "group_algo_with_time", false);
    context.speed_info.filament_change_time = print_config.machine_load_filament_time + print_config.machine_unload_filament_time;
    // "machine_switch_extruder_time" is renamed to "machine_tool_change_time" on load, so the old name always read 0.
    // Rack printers get the time of a hotend swap, as Bambu Studio; other printers keep the 0 they always had.
    context.speed_info.extruder_change_time = print_config.handle_hotend_as_extruder.value ?
        float(print_config.machine_tool_change_time.value) : cfg_float(print_config, "machine_switch_extruder_time", 0.0);
    {
        double load_time   = print_config.machine_load_filament_time;
        double unload_time = print_config.machine_unload_filament_time;
        context.speed_info.change_time_params.standard_load_time   = static_cast<float>(load_time);
        context.speed_info.change_time_params.standard_unload_time = static_cast<float>(unload_time);
        context.speed_info.change_time_params.selector_load_time   = static_cast<float>(load_time / 2);
        context.speed_info.change_time_params.selector_unload_time = static_cast<float>(unload_time / 2);
    }

    context.machine_info.machine_filament_info    = machine_filament_info;
    context.machine_info.nozzle_loaded_filaments  = print->get_nozzle_loaded_filament_info();
    context.machine_info.max_group_size           = std::move(group_size);
    context.machine_info.master_extruder_id       = topology.master_tool;
    context.machine_info.prefer_non_model_filament = prefer_non_model_filament;

    context.group_info.total_filament_num  = (int)(filament_nums);
    context.group_info.max_gap_threshold   = 0.01;
    context.group_info.strategy            = FGStrategy::BestCost;
    context.group_info.mode                = fg_mode;
    context.group_info.ignore_ext_filament = ignore_ext_filament;
    context.group_info.has_filament_switcher = has_filament_switcher;

    // Hybrid flow lets grouping choose the flow type for the filament.
    if (uses_filament_volume_map(print_config, mode))
        context.group_info.filament_volume_map = print_config.filament_volume_map.values;
    else
        context.group_info.filament_volume_map = std::vector<int>(filament_nums, (int)(NozzleVolumeType::nvtHybrid));

    context.nozzle_info.nozzle_list = MultiNozzleUtils::build_nozzle_list(topology);

    // Multi nozzle diameter mode keeps every nozzle and restricts each filament to its chosen
    // diameter in the solver. With the mode off only nozzles of the printer's diameter are usable.
    const bool multi_diameter_mode = multi_nozzle_diameter_mode_enabled(print->full_print_config());
    if (multi_diameter_mode) {
        // Match NozzleInfo::diameter in the solver ("0.60" from the filament list becomes "0.6").
        context.model_info.selected_nozzle_diameters = MultiNozzleUtils::nozzle_diameter_keys_for_filaments(print_config.filament_diameter_map.values);
        context.model_info.selected_nozzle_diameters.resize(filament_nums);
    } else {
        // An empty diameter list keeps the loaded-spool matcher and equivalent-nozzle grouping enabled.
        MultiNozzleUtils::leave_out_other_sizes(context.nozzle_info.nozzle_list, print_config.nozzle_diameter.values);
    }

    // Hotend rack printers (H3C): one extruder carries the whole rack. Each hotend holds as many filaments as lanes
    // feed it, and at least one, loaded at the start of the print. In Auto For Match each filament goes on the hotend
    // loaded with a matching spool; a hotend then also holds every filament the printer reports in a unit bound to it,
    // and the matching adds hotends as it needs them. In the other automatic modes, and in Auto For Match when the
    // printer reports nothing loaded, virtual hotends (copies of a real one of the size the filament needs) take the
    // filaments that outnumber those places, to be mapped onto trays when the print starts. Ported from BambuStudio.
    // The manual mode keeps its own assignment (BambuStudio rewrote it for this; not ported).
    if (is_single_ext_multi_nozzle(print->full_print_config()) && is_auto_filament_map_mode(mode)) {
        // The capacity is per nozzle now; the one extruder may hold every filament.
        context.machine_info.max_group_size = { int(filament_nums) };
        std::vector<MultiNozzleUtils::NozzleInfo> &nozzle_list = context.nozzle_info.nozzle_list;
        if (mode == FilamentMapMode::fmmAutoForMatch)
            context.machine_info.nozzle_loaded_filaments =
                MultiNozzleUtils::rack_loaded_filaments_by_group(topology, nozzle_list, print->get_nozzle_loaded_filament_info());
        if (mode == FilamentMapMode::fmmAutoForMatch && has_installed_loaded_nozzle(context)) {
            // The topology counts the lanes that feed each hotend, its own lane plus the trays of a unit on it, when
            // the settings name that unit (extruder_ams_count). Which hotend an extra unit is bound to is only in the
            // printer's report, which the topology doesn't take yet, so a hotend also holds its own lane plus each tray
            // the printer reports bound to it alone, by the same rule. The report gives a
            // unit's trays a place of their own on one hotend only, so two hotends never count the same trays.
            std::vector<int> capacities = MultiNozzleUtils::rack_hotend_capacities(topology, nozzle_list);
            MultiNozzleUtils::add_reported_rack_places(capacities, nozzle_list, context.machine_info.nozzle_loaded_filaments);
            context.nozzle_info.per_nozzle_capacity = std::move(capacities);
        } else {
            const std::string default_diameter = print_config.nozzle_diameter.values.empty() ? std::string() :
                                                                                              format_diameter_to_str(print_config.nozzle_diameter.values.front());
            context.nozzle_info.per_nozzle_capacity =
                MultiNozzleUtils::add_virtual_rack_hotends(topology, nozzle_list, collect_sorted_used_filaments(layer_filaments),
                                                           context.model_info.selected_nozzle_diameters, default_diameter);
        }
    }

    context.nozzle_info.extruder_nozzle_list = build_extruder_nozzle_list(context.nozzle_info.nozzle_list);

    if (context.nozzle_info.nozzle_list.empty())
        throw Slic3r::RuntimeError(_L("No valid nozzle found. Please check nozzle count."));

    if (!nozzle_status.empty())
        context.nozzle_info.nozzle_status = nozzle_status;

    auto used_filaments = collect_sorted_used_filaments(layer_filaments);

    // add_volume_type_limits: only for single-nozzle-per-extruder machines (H2D and the like). A
    // filament whose forbidden nozzle-volume-type matches an extruder's (only) nozzle becomes
    // unprintable on that extruder; conflicts printable nowhere are dropped.
    if (!has_multiple_nozzle) {
        std::vector<std::set<int>> ext_unprintable_filaments_with_volume = ext_unprintable_filaments;
        for (auto& nozzle : context.nozzle_info.nozzle_list) {
            for (auto fil_id : used_filaments) {
                auto unprintable_vols = context.model_info.unprintable_volumes[fil_id];
                if (unprintable_vols.count(nozzle.volume_type) && nozzle.extruder_id >= 0 && nozzle.extruder_id < (int)ext_unprintable_filaments_with_volume.size())
                    ext_unprintable_filaments_with_volume[nozzle.extruder_id].insert(fil_id);
            }
        }
        for (auto fil_id : used_filaments) {
            auto& limits = ext_unprintable_filaments_with_volume;
            if (std::all_of(limits.begin(), limits.end(), [fil_id](const std::set<int>& s) { return s.count(fil_id) > 0; }))
                for (auto& s : limits)
                    s.erase(fil_id);
        }
        context.model_info.unprintable_filaments = ext_unprintable_filaments_with_volume;
    }

    return context;
}

// Orca: the master-extruder preference for flush-mode grouping. It keeps a light-filament print on the
// master extruder, which the engine's own in-enum penalty is too weak to do against a non-zero
// right-extruder self-flush term in the flush matrix (that term pulls a lone filament onto the
// non-master extruder). It lives in this slicing wrapper, not in the FilamentGroup
// engine, so the engine and its golden tests stay comparable with BambuStudio's. It only breaks ties
// against the filaments loaded in the printer: get_recommended_filament_maps keeps the engine's
// grouping when that matches them better.
static bool can_swap_extruder_groups(int extruder_id_0, const std::set<int>& group_0, int extruder_id_1, const std::set<int>& group_1, const FilamentGroupContext& ctx)
{
    using namespace FilamentGroupUtils;
    std::vector<std::set<int>> extruder_unprintables(2);
    {
        std::vector<std::set<int>> unprintable_filaments = ctx.model_info.unprintable_filaments;
        remove_shared(unprintable_filaments);
        std::map<int, std::vector<int>> unplaceable_limits;
        for (int group_id : {extruder_id_0, extruder_id_1})
            if (group_id >= 0 && group_id < (int)unprintable_filaments.size())
                for (auto f : unprintable_filaments[group_id])
                    unplaceable_limits[f].emplace_back(group_id);
        for (auto& elem : unplaceable_limits) sort_remove_duplicates(elem.second);
        for (auto& elem : unplaceable_limits)
            for (auto& eid : elem.second) {
                if (eid == extruder_id_0) extruder_unprintables[0].insert(elem.first);
                if (eid == extruder_id_1) extruder_unprintables[1].insert(elem.first);
            }
    }
    for (auto fid : group_0) if (extruder_unprintables[1].count(fid) > 0) return false;
    for (auto fid : group_1) if (extruder_unprintables[0].count(fid) > 0) return false;
    const auto& mgs = ctx.machine_info.max_group_size;
    if (extruder_id_0 < (int)mgs.size() && extruder_id_1 < (int)mgs.size() &&
        mgs[extruder_id_0] >= (int)group_0.size() && mgs[extruder_id_1] >= (int)group_1.size() &&
        (mgs[extruder_id_0] < (int)group_1.size() || mgs[extruder_id_1] < (int)group_0.size()))
        return false;
    return true;
}

// Balance a filament->nozzle map toward the master extruder. If the other extruder with the most used
// filaments (the first on a tie) holds strictly more than the master and the swap is valid, swap the
// extruders of the two groups. The exact nozzle within an extruder does not affect static g-code (which
// emits H-1), so re-nozzling round-robin is byte-safe.
static std::vector<int> apply_master_extruder_preference(const FilamentGroupContext& ctx, const std::vector<unsigned int>& used_filaments, std::vector<int> nozzle_ret)
{
    const auto& extruder_nozzle_list = ctx.nozzle_info.extruder_nozzle_list;
    int master = ctx.machine_info.master_extruder_id;
    if (extruder_nozzle_list.size() < 2 || extruder_nozzle_list.count(master) == 0) return nozzle_ret;
    auto ext_of_nozzle = [&](int nid) -> int {
        return (nid >= 0 && nid < (int)ctx.nozzle_info.nozzle_list.size()) ? ctx.nozzle_info.nozzle_list[nid].extruder_id : -1;
    };
    std::map<int, std::set<int>> groups;
    for (auto fu : used_filaments) {
        int f = (int)fu;
        if (f >= (int)nozzle_ret.size()) continue;
        int e = ext_of_nozzle(nozzle_ret[f]);
        if (extruder_nozzle_list.count(e) > 0) groups[e].insert(f);
    }
    int other = -1;
    for (const auto& [extruder_id, nozzles] : extruder_nozzle_list)
        if (extruder_id != master && (other < 0 || groups[extruder_id].size() > groups[other].size()))
            other = extruder_id;
    const std::set<int>& group_master = groups[master];
    const std::set<int>& group_other  = groups[other];
    // Never swaps a support-only filament off a Bowden extruder.
    auto holds_preferred_support = [&ctx](int extruder_id, const std::set<int>& group) {
        const auto& prefers_support = ctx.machine_info.prefer_non_model_filament;
        return extruder_id < (int)prefers_support.size() && prefers_support[extruder_id] &&
               std::any_of(group.begin(), group.end(), [&ctx](int f) {
                   return ctx.model_info.filament_info[f].usage_type == FilamentUsageType::SupportOnly;
               });
    };
    if (group_other.size() > group_master.size() &&
        !holds_preferred_support(master, group_master) && !holds_preferred_support(other, group_other) &&
        can_swap_extruder_groups(other, group_other, master, group_master, ctx)) {
        const auto& master_nozzles = extruder_nozzle_list.at(master);
        const auto& other_nozzles  = extruder_nozzle_list.at(other);
        if (!master_nozzles.empty() && !other_nozzles.empty()) {
            int mi = 0, oi = 0;
            for (auto f : group_other)  nozzle_ret[f] = master_nozzles[(mi++) % master_nozzles.size()];
            for (auto f : group_master) nozzle_ret[f] = other_nozzles[(oi++) % other_nozzles.size()];
        }
    }
    return nozzle_ret;
}

// Whether a filament set to one flow type can print on a nozzle of the other. Hybrid stands for any flow type.
static bool flow_types_match(NozzleVolumeType filament_volume, NozzleVolumeType nozzle_volume)
{
    return filament_volume == nvtHybrid || nozzle_volume == nvtHybrid || filament_volume == nozzle_volume;
}

// Orca: on a nozzle rack, filament_nozzle_map can name rack positions, so a manual map is resolved
// against the topology's nozzle list, which keeps each position's number, diameter and flow type.
// The map can also hold plain grouping keys, so its values are read as positions only when every used
// filament points at an installed nozzle of its own extruder (filament_map, 0-based) with a matching
// flow type. std::nullopt otherwise and on a printer without a rack. Same rule as Bambu Studio's
// resolve_manual_nozzle_map_to_index().
static std::optional<MultiNozzleUtils::LayeredNozzleGroupResult> group_result_from_rack_positions(
    const MachineTopology&           topology,
    const std::vector<int>&          filament_map,
    const std::vector<int>&          filament_volume_map,
    const std::vector<int>&          filament_nozzle_map,
    const std::vector<unsigned int>& used_filaments)
{
    if (!topology.has_nozzle_rack())
        return std::nullopt;
    const std::vector<MultiNozzleUtils::NozzleInfo> nozzle_list = MultiNozzleUtils::build_nozzle_list(topology);
    const auto names_position = [&](unsigned int filament_id) {
        if (filament_id >= filament_map.size() || filament_id >= filament_volume_map.size() || filament_id >= filament_nozzle_map.size())
            return false;
        const int position = filament_nozzle_map[filament_id];
        if (position < 0 || size_t(position) >= nozzle_list.size())
            return false;
        const MultiNozzleUtils::NozzleInfo& nozzle = nozzle_list[size_t(position)];
        return nozzle.installed && nozzle.extruder_id == filament_map[filament_id] &&
               flow_types_match(NozzleVolumeType(filament_volume_map[filament_id]), nozzle.volume_type);
    };
    if (!std::all_of(used_filaments.begin(), used_filaments.end(), names_position)) {
        BOOST_LOG_TRIVIAL(info) << "Filament nozzle map does not name rack positions, using the per-type nozzle list";
        return std::nullopt;
    }
    return MultiNozzleUtils::LayeredNozzleGroupResult::create(filament_nozzle_map, nozzle_list, used_filaments);
}

// Nozzle-centric grouping. Dispatches by FilamentMapMode and returns a nozzle-aware
// LayeredNozzleGroupResult. For single-extruder printers (X1/P1/A1/H2S) the grouping engine is not
// invoked — the trivial all-master map is wrapped in a single-nozzle result, so their g-code is
// unaffected. Multi-extruder (H2D) grouping runs the nozzle-centric FilamentGroup engine;
// multi-nozzle (H2C/A2L) resolves to a nozzle-granular result.
MultiNozzleUtils::LayeredNozzleGroupResult ToolOrdering::get_recommended_filament_maps(const std::vector<std::vector<unsigned int>>& layer_filaments, const Print* print, FilamentMapMode mode, const std::vector<std::set<int>>& physical_unprintables, const std::vector<std::set<int>>& geometric_unprintables, const std::map<int, std::set<NozzleVolumeType>>& unprintable_volumes, const std::unordered_map<int, int>& nozzle_status)
{
    using namespace MultiNozzleUtils;

    if (!print || layer_filaments.empty())
        return LayeredNozzleGroupResult();

    const auto&  print_config  = print->config();
    size_t       filament_nums = print_config.filament_colour.values.size();
    size_t       extruder_nums = print_config.nozzle_diameter.values.size();
    auto         used_filaments = collect_sorted_used_filaments(layer_filaments);
    bool         has_multiple_nozzle = print->topology()->has_nozzle_rack();
    bool         has_multiple_extruder = extruder_nums > 1;

    auto nozzle_list = build_default_nozzle_list(print_config, extruder_nums);

    // Manual mode: build directly from the user's filament->extruder map.
    if (mode == FilamentMapMode::fmmManual && !has_multiple_nozzle) {
        auto manual_filament_map = print_config.filament_map.values;
        std::transform(manual_filament_map.begin(), manual_filament_map.end(), manual_filament_map.begin(), [](int v) { return v - 1; });
        auto result = LayeredNozzleGroupResult::create(manual_filament_map, nozzle_list, used_filaments);
        return result ? *result : LayeredNozzleGroupResult();
    }

    const bool rack_map = mode == fmmNozzleManual && multi_nozzle_diameter_mode_enabled(print->full_print_config());
    if (rack_map) {
        const auto nozzles = build_nozzle_list(*print->topology());
        if (validate_rack_assignments(print_config, nozzles, used_filaments)) {
            auto result = LayeredNozzleGroupResult::create(print_config.filament_nozzle_map.values, nozzles, used_filaments);
            return result ? *result : LayeredNozzleGroupResult();
        }
        // Auto For Match falls back to the flush solver when no loaded spools are known.
        mode = fmmAutoForMatch;
    }
    if (mode == FilamentMapMode::fmmNozzleManual) {
        for (unsigned int filament : used_filaments) {
            const auto blocked = unprintable_volumes.find(int(filament));
            if (filament >= print_config.filament_volume_map.values.size() ||
                (blocked != unprintable_volumes.end() &&
                 blocked->second.count(NozzleVolumeType(print_config.filament_volume_map.values[filament])) != 0))
                return LayeredNozzleGroupResult();
        }
        auto manual_filament_map = print_config.filament_map.values;
        std::transform(manual_filament_map.begin(), manual_filament_map.end(), manual_filament_map.begin(), [](int v) { return v - 1; });
        float diameter = print_config.nozzle_diameter.values.empty() ? 0.4f : (float)print_config.nozzle_diameter.values.front();
        // Orca: create() indexes the volume/nozzle maps per used filament with no bounds check, so
        // pass them only when a producer sized them to the filament count (mis-sized maps can
        // arrive from stale projects or CLI runs until the per-filament synthesis lands there).
        // Without valid maps the fully-manual request cannot be honoured; return the empty result,
        // the same failure an unsatisfiable create() yields.
        std::optional<LayeredNozzleGroupResult> nozzle_result;
        if (print_config.filament_volume_map.values.size() == filament_nums &&
            print_config.filament_nozzle_map.values.size() == filament_nums) {
            nozzle_result = group_result_from_rack_positions(*print->topology(), manual_filament_map, print_config.filament_volume_map.values, print_config.filament_nozzle_map.values, used_filaments);
            if (!nozzle_result)
                nozzle_result = LayeredNozzleGroupResult::create(used_filaments, manual_filament_map, print_config.filament_volume_map.values, print_config.filament_nozzle_map.values, get_extruder_nozzle_stats(print_config.extruder_nozzle_stats.values), diameter);
        }
        if (!nozzle_result)
            BOOST_LOG_TRIVIAL(error) << "Failed to build nozzle group result from filament nozzle map!";
        return nozzle_result ? *nozzle_result : LayeredNozzleGroupResult();
    }

    int              master_extruder_id = print_config.master_extruder_id.value - 1;
    std::vector<int> ret(filament_nums, master_extruder_id);

    // Where filament_map does not assign the extruders, filament n prints on extruder n.
    if (has_multiple_extruder && !print->filament_map_assigns_tools()) {
        for (size_t i = 0; i < filament_nums && i < extruder_nums; i++)
            ret[i] = (int)i;
        auto result_opt = LayeredNozzleGroupResult::create(ret, nozzle_list, used_filaments);
        return result_opt ? *result_opt : LayeredNozzleGroupResult();
    }

    if (has_multiple_extruder || has_multiple_nozzle) {
        auto context = build_filament_group_context(print, layer_filaments, physical_unprintables, geometric_unprintables, unprintable_volumes, mode, nozzle_status);
        if (rack_map)
            context.model_info.pinned_nozzles = print_config.filament_nozzle_map.values;

        // other_layers_seq custom-sequence lambda (1-based layer/extruder). Only threaded for the
        // single-nozzle-per-extruder engine.
        std::vector<LayerPrintSequence> other_layers_seqs = get_other_layers_print_sequence(print_config.other_layers_print_sequence_nums.value, print_config.other_layers_print_sequence.values);
        auto get_custom_seq = [other_layers_seqs](int layer_idx, std::vector<int>& out_seq) -> bool {
            for (size_t idx = other_layers_seqs.size() - 1; idx != size_t(-1); --idx) {
                const auto& other_layers_seq = other_layers_seqs[idx];
                if (layer_idx + 1 >= other_layers_seq.first.first && layer_idx + 1 <= other_layers_seq.first.second) {
                    out_seq = other_layers_seq.second;
                    return true;
                }
            }
            return false;
        };

        if (has_multiple_nozzle && mode == FilamentMapMode::fmmManual) {
            // A rack printer, as Bambu Studio: with an AMS connected the AMS group of the filament grouping dialog
            // prints with the AMS-fed nozzle; every other filament takes a fixed nozzle of its own, by slot.
            int  ams_nozzle_idx = -1;
            auto rack_nozzles   = rack_manual_nozzle_list(*print, ams_nozzle_idx);
            if (!rack_nozzles.empty()) {
                auto map = build_manual_nozzle_map(print_config, rack_nozzles, used_filaments, ams_nozzle_idx, filament_nums,
                                                   multi_nozzle_diameter_mode_enabled(print->full_print_config()));
                if (map.empty())
                    throw Slic3r::RuntimeError(_L("Nozzle assignment error: no compatible fixed nozzle is available for the fixed filament group. Please check the nozzle setup or regroup."));
                auto result_opt = LayeredNozzleGroupResult::create(map, rack_nozzles, used_filaments);
                return result_opt ? *result_opt : LayeredNozzleGroupResult();
            }
            auto manual_filament_map = print_config.filament_map.values;
            std::transform(manual_filament_map.begin(), manual_filament_map.end(), manual_filament_map.begin(), [](int v) { return v - 1; });
            ret = calc_filament_group_for_manual_multi_nozzle(manual_filament_map, context);
        } else if (has_multiple_nozzle && mode == FilamentMapMode::fmmAutoForMatch && is_single_ext_multi_nozzle(print->full_print_config()) &&
                   has_installed_loaded_nozzle(context)) {
            // A hotend rack: each filament goes on the hotend loaded with a matching spool.
            ret = calc_filament_group_for_nozzle_match(context);
        } else if (has_multiple_nozzle && mode == FilamentMapMode::fmmAutoForMatch && !is_single_ext_multi_nozzle(print->full_print_config())) {
            ret = calc_filament_group_for_match_multi_nozzle(context);
        } else {
            // A hotend rack in Auto For Match whose printer reports nothing loaded has no spool to match: every filament
            // has to be loaded by hand wherever it goes, so the grouping that flushes least saves the most filament.
            if (mode == FilamentMapMode::fmmAutoForMatch && has_multiple_nozzle)
                context.group_info.mode = FGMode::FlushMode;
            // On single-nozzle extruders TPU prints alone on the master, and the engine spreads the rest over
            // the other extruders when there is more than one.
            auto tpu_filaments = get_filament_by_type(used_filaments, &print_config, "TPU");
            const bool split_tpu = !has_multiple_nozzle && !tpu_filaments.empty();
            const int  master    = context.machine_info.master_extruder_id;
            if (split_tpu && extruder_nums == 2) {
                ret = std::vector<int>(context.group_info.total_filament_num, master);
                for (size_t fidx = 0; fidx < (size_t)context.group_info.total_filament_num; ++fidx)
                    ret[fidx] = tpu_filaments.count((int)fidx) ? master : (1 - master);
            } else {
                if (split_tpu) {
                    // A filament whose own limits would leave it no extruder after the pin is not pinned.
                    auto& unprintables = context.model_info.unprintable_filaments;
                    for (auto f : used_filaments) {
                        const bool       tpu     = tpu_filaments.count((int)f) > 0;
                        bool             allowed = false;
                        std::vector<int> pinned_off;
                        for (int eid = 0; eid < (int)unprintables.size(); ++eid) {
                            if ((eid == master) != tpu)
                                pinned_off.emplace_back(eid);
                            else if (unprintables[eid].count((int)f) == 0)
                                allowed = true;
                        }
                        if (allowed)
                            for (int eid : pinned_off)
                                unprintables[eid].insert((int)f);
                    }
                }
                FilamentGroup fg(context);
                if (!has_multiple_nozzle)
                    fg.get_custom_seq = get_custom_seq;
                ret = fg.calc_filament_group();
                // Flush mode prefers the master extruder; match mode groups by the AMS colours alone.
                // select_best_group_for_ams keeps the first candidate on a tie and when the printer
                // reports no filaments, so the preferred grouping loses only to one that matches the
                // loaded filaments strictly better.
                if (context.group_info.mode == FGMode::FlushMode) {
                    std::vector<int> preferred = apply_master_extruder_preference(context, used_filaments, ret);
                    std::vector<FilamentGroupUtils::FilamentInfo> used_filament_info;
                    for (auto f : used_filaments)
                        used_filament_info.emplace_back(context.model_info.filament_info[f]);
                    // The context's nozzle list, which the nozzle ids in ret index (one entry per
                    // physical nozzle), not the one-per-extruder nozzle_list above.
                    ret = select_best_group_for_ams({preferred, ret}, context.nozzle_info.nozzle_list, used_filaments, used_filament_info,
                                                    context.machine_info.machine_filament_info, context.group_info.has_filament_switcher);
                }
            }
        }

        if (has_multiple_nozzle) {
            auto result_opt = LayeredNozzleGroupResult::create(ret, context.nozzle_info.nozzle_list, used_filaments);
            if (!result_opt)
                return LayeredNozzleGroupResult();
            auto result = *result_opt;
            if (mode == FilamentMapMode::fmmManual) {
                // Manual grouping must reproduce the user's filament->extruder map exactly; a
                // deviation means the requested assignment cannot be satisfied by the nozzle
                // inventory, which must surface as a slicing error instead of silently regrouping.
                auto result_map = result.get_extruder_map();
                for (auto fid : used_filaments) {
                    if (result_map[fid] != print_config.filament_map.values[fid] - 1) {
                        throw Slic3r::RuntimeError(_L("Group error in manual mode. Please check nozzle count or regroup."));
                    }
                }
            }
            return result;
        }
    }

    auto result_opt = LayeredNozzleGroupResult::create(ret, nozzle_list, used_filaments);
    return result_opt ? *result_opt : LayeredNozzleGroupResult();
}

FilamentChangeStats ToolOrdering::get_filament_change_stats(FilamentChangeMode mode)
{
    switch (mode)
    {
    case Slic3r::ToolOrdering::SingleExt:
        return m_stats_by_single_extruder;
    case Slic3r::ToolOrdering::MultiExtBest:
        return m_stats_by_multi_extruder_best;
    case Slic3r::ToolOrdering::MultiExtCurr:
        return m_stats_by_multi_extruder_curr;
    default:
        break;
    }
    return m_stats_by_single_extruder;
}

// Build one logical nozzle per extruder. This is the single-nozzle grouping:
// nozzle group_id == extruder_id. Kept file-local.
static std::vector<MultiNozzleUtils::NozzleInfo> build_default_nozzle_list(const PrintConfig &print_config, size_t extruder_nums)
{
    using namespace MultiNozzleUtils;
    std::vector<NozzleInfo> nozzle_list;
    for (size_t idx = 0; idx < extruder_nums; ++idx) {
        NozzleInfo tmp;
        tmp.diameter    = format_diameter_to_str(print_config.nozzle_diameter.values[idx]);
        tmp.group_id    = static_cast<int>(idx);
        tmp.extruder_id = static_cast<int>(idx);
        // nozzle_volume_type may be shorter than nozzle_diameter on some Orca profiles; default to Standard.
        tmp.volume_type = idx < print_config.nozzle_volume_type.values.size()
                              ? NozzleVolumeType(print_config.nozzle_volume_type.values[idx])
                              : nvtStandard;
        nozzle_list.emplace_back(std::move(tmp));
    }
    return nozzle_list;
}

// Build a LayeredNozzleGroupResult from an already-resolved 0-based
// filament->extruder map. Used by the by-object (sequential) path, whose grouping is decided
// earlier in Print.cpp — here we only wrap the config map. For single-nozzle-per-extruder printers
// (the common case incl. H2D) each filament resolves to its extruder's one logical nozzle
// (nozzle_id == extruder_id). For a multi-nozzle printer the config's per-filament nozzle/volume
// choice is resolved via the 6-argument create (the per-layer engine owns the auto
// sequential path proper).
static MultiNozzleUtils::LayeredNozzleGroupResult build_group_result_from_map(
    const PrintConfig&               print_config,
    const MachineTopology&           topology,
    const std::vector<int>&          filament_map_0based,
    const std::vector<unsigned int>& used_filaments,
    const ConfigBase*                full_config = nullptr)
{
    using namespace MultiNozzleUtils;
    if (full_config && multi_nozzle_diameter_mode_enabled(*full_config)) {
        // Multi-diameter: the filaments are mapped to rack slots, not to extruders.
        const auto nozzles = build_nozzle_list(topology);
        auto result = LayeredNozzleGroupResult::create(print_config.filament_nozzle_map.values, nozzles, used_filaments);
        return result ? *result : LayeredNozzleGroupResult();
    }
    const size_t extruder_nums = print_config.nozzle_diameter.values.size();
    const size_t filament_nums = print_config.filament_colour.values.size();
    const bool   has_multiple_nozzle = std::any_of(print_config.extruder_max_nozzle_count.values.begin(), print_config.extruder_max_nozzle_count.values.end(),
                                                   [](int v) { return v > 1; });
    // Orca: same sizing guard as the manual grouping paths — create() indexes the volume/nozzle
    // maps per used filament with no bounds check, so only maps sized to the filament count are
    // trusted (mis-sized maps can arrive from stale projects or CLI runs until the per-filament
    // synthesis lands there). Unsized maps fall through to the extruder-level wrap below.
    if (has_multiple_nozzle &&
        print_config.filament_volume_map.values.size() == filament_nums &&
        print_config.filament_nozzle_map.values.size() == filament_nums) {
        if (auto g = group_result_from_rack_positions(topology, filament_map_0based, print_config.filament_volume_map.values, print_config.filament_nozzle_map.values, used_filaments))
            return *g;
        float diameter = print_config.nozzle_diameter.values.empty() ? 0.4f : static_cast<float>(print_config.nozzle_diameter.values.front());
        if (auto g = LayeredNozzleGroupResult::create(used_filaments, filament_map_0based, print_config.filament_volume_map.values, print_config.filament_nozzle_map.values, get_extruder_nozzle_stats(print_config.extruder_nozzle_stats.values), diameter))
            return *g;
    }
    auto nozzle_list = build_default_nozzle_list(print_config, extruder_nums);
    if (auto group = LayeredNozzleGroupResult::create(filament_map_0based, nozzle_list, used_filaments))
        return *group;
    return LayeredNozzleGroupResult();
}

// Per-layer nozzle-state refinement. Given a per-range grouping result and the
// physical nozzle occupancy (nozzles_state: nozzle_id -> filament currently loaded), it re-matches
// each logical nozzle to a physical nozzle *within its extruder* by a MinFlushFlowSolver that
// rewards keeping an already-loaded filament (cost -1) and otherwise charges the averaged flush.
// Returns a new result carrying the remapped default filament->nozzle map (falls back to the input
// result if the remap cannot be built). File-local: only the per-layer engine below calls it.
static MultiNozzleUtils::LayeredNozzleGroupResult refine_groups_by_Nozzle_State(
    const FilamentGroupContext&                       ctx,
    const MultiNozzleUtils::LayeredNozzleGroupResult& group,
    const std::unordered_map<int, int>&               nozzles_state)
{
    std::vector<std::vector<int>> nozzle_fils(ctx.nozzle_info.nozzle_list.size());
    auto fils        = group.get_used_filaments(0);
    auto fil_noz_map = group.get_layer_filament_nozzle_map(0);

    for (auto fil : fils)
        nozzle_fils[fil_noz_map[fil]].emplace_back(fil);

    // 1. Collect the nozzles each filament may NOT use.
    std::map<int, std::set<int>> fil_unplaceable_nozs;
    for (auto fil : fils) {
        std::set<NozzleVolumeType> unprintable_volumes;
        if (ctx.model_info.unprintable_volumes.count(fil))
            unprintable_volumes = ctx.model_info.unprintable_volumes.at(fil);
        auto expected_volume = ctx.group_info.filament_volume_map[fil];

        for (int noz = 0; noz < (int) ctx.nozzle_info.nozzle_list.size(); noz++) {
            auto noz_info             = ctx.nozzle_info.nozzle_list[noz];
            int  ext_id               = noz_info.extruder_id;
            auto ext_unprintable_fils = ctx.model_info.unprintable_filaments[ext_id];
            if (ext_unprintable_fils.count(fil) > 0 ||
                !flow_types_match(NozzleVolumeType(expected_volume), noz_info.volume_type) || (unprintable_volumes.count(noz_info.volume_type) != 0))
                fil_unplaceable_nozs[fil].insert(noz);
        }
    }

    // 2. Global nozzle-match result.
    std::unordered_map<int, int> global_uv_match;

    // 3. Solve one min-cost flow per extruder.
    for (const auto& [ext_id, ext_nozzles] : ctx.nozzle_info.extruder_nozzle_list) {
        if (ext_nozzles.empty()) continue;

        // 3.1. u_nodes / v_nodes for this extruder.
        std::vector<int> u_nodes = ext_nozzles;
        std::vector<int> v_nodes = ext_nozzles;

        // 3.2. global nozzle id -> local index.
        std::unordered_map<int, int> global_to_local;
        for (size_t i = 0; i < ext_nozzles.size(); ++i)
            global_to_local[ext_nozzles[i]] = static_cast<int>(i);

        // 3.3. cost matrix for this extruder.
        std::vector<std::vector<float>>           cost_matrix(u_nodes.size(), std::vector<float>(v_nodes.size(), std::numeric_limits<float>::max()));
        std::unordered_map<int, std::vector<int>> uv_unlink_limits;

        for (size_t local_u = 0; local_u < u_nodes.size(); ++local_u) {
            int           u_node = u_nodes[local_u];
            std::set<int> unlink_v_local;
            auto          u_fils = nozzle_fils[u_node];

            // Collect the v_nodes this u_node may NOT connect to (as local indices).
            for (auto fil : u_fils) {
                for (auto unplaceable_noz : fil_unplaceable_nozs[fil]) {
                    if (global_to_local.count(unplaceable_noz))
                        unlink_v_local.insert(global_to_local[unplaceable_noz]);
                }
            }
            uv_unlink_limits[static_cast<int>(local_u)].assign(unlink_v_local.begin(), unlink_v_local.end());

            // 3.4. compute costs.
            for (size_t local_v = 0; local_v < v_nodes.size(); ++local_v) {
                int   v_node = v_nodes[local_v];
                float cost   = 0;
                if (unlink_v_local.count(static_cast<int>(local_v))) continue;

                std::optional<unsigned int> v_fil_opt = std::nullopt;
                if (nozzles_state.count(v_node))
                    v_fil_opt = nozzles_state.at(v_node);

                if (!v_fil_opt.has_value() || v_fil_opt.value() >= ctx.model_info.filament_info.size()) {
                    cost = 0;
                } else {
                    int v_fil = v_fil_opt.value();
                    if (std::find(u_fils.begin(), u_fils.end(), v_fil) != u_fils.end())
                        cost = -1;
                    else {
                        for (auto u_fil : u_fils)
                            cost += ctx.model_info.flush_matrix[ext_id][u_fil][v_fil];
                        if (u_fils.size() > 0)
                            cost /= u_fils.size();
                    }
                }

                cost_matrix[local_u][local_v] = cost;
            }
        }

        // 3.5. min-cost flow -> nozzle match for this extruder.
        std::vector<int> local_u_nodes(u_nodes.size());
        std::vector<int> local_v_nodes(v_nodes.size());
        std::iota(local_u_nodes.begin(), local_u_nodes.end(), 0);
        std::iota(local_v_nodes.begin(), local_v_nodes.end(), 0);

        MinFlushFlowSolver solver(cost_matrix, local_u_nodes, local_v_nodes, {}, uv_unlink_limits);
        auto               local_match = solver.solve();

        // 3.6. local match -> global match.
        for (size_t local_u = 0; local_u < u_nodes.size(); ++local_u) {
            int global_u = u_nodes[local_u];
            int local_v  = local_match[static_cast<int>(local_u)];
            if (local_v == MaxFlowGraph::INVALID_ID || local_v < 0 || local_v >= static_cast<int>(v_nodes.size()))
                continue;
            int global_v = v_nodes[local_v];
            global_uv_match[global_u] = global_v;
        }
    }

    // 4. Build the new group_result.
    std::vector<int> new_default_filament_nozzle_maps = group.get_layer_filament_nozzle_map(-1);

    for (auto fil : fils) {
        int ori_noz = new_default_filament_nozzle_maps[fil];
        if (global_uv_match.count(ori_noz))
            new_default_filament_nozzle_maps[fil] = global_uv_match[ori_noz];
    }

    auto new_group = MultiNozzleUtils::LayeredNozzleGroupResult::create(new_default_filament_nozzle_maps, ctx.nozzle_info.nozzle_list, fils);
    if (!new_group.has_value()) new_group = group;

    return *new_group;
}

// Used as an unordered_map key over a filament-set (the per-layer filament combo).
struct VectorHash
{
    size_t operator()(const std::vector<unsigned int>& v) const
    {
        size_t seed = v.size();
        for (auto& elem : v)
            seed ^= std::hash<unsigned int>()(elem) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
        return seed;
    }
};

// The per-layer regroup engine. Layers are grouped into
// contiguous runs sharing the same filament set ("combo ranges"); a NozzleStatusRecorder carries the
// physical nozzle occupancy across ranges so the selector rewards keeping an already-loaded filament.
// Per range: get_recommended_filament_maps -> refine_groups_by_Nozzle_State (nozzle re-match) ->
// reorder_filaments_for_multi_nozzle_extruder (in-range ordering). Emits a per-layer
// filament->nozzle match + filament order. Orca: there is no ToolOrdering::OrderingContext here, so
// the custom-sequence function is passed directly instead. Only the dynamic branch
// (H2C selector, is_dynamic_group_reorder) calls this.
static std::vector<FilamentPlanRes> plan_filament_mapping_and_order_by_combo_ranges(
    Print*                                            print,
    const FilamentGroupContext&                       ctx,
    const std::function<bool(int, std::vector<int>&)> get_custom_seq,
    const FilamentMapMode                             mode,
    const std::vector<std::set<int>>&                 physical_unprintables,
    const std::vector<std::set<int>>&                 geometric_unprintables,
    const std::map<int, std::set<NozzleVolumeType>>&  unprintable_volumes,
    MultiNozzleUtils::NozzleStatusRecorder*           io_nozzle_status)
{
    std::vector<FilamentPlanRes> results;

    const auto& layer_fils = ctx.model_info.layer_filaments;
    if (layer_fils.empty())
        return results;

    results.resize(layer_fils.size());

    // key: the sorted+deduped filament set used by a layer; value: the contiguous [start,end] runs.
    std::unordered_map<std::vector<unsigned int>, std::vector<std::pair<int, int>>, VectorHash> filament_combo_ranges;
    for (int layer_idx = 0; layer_idx < static_cast<int>(layer_fils.size()); ++layer_idx) {
        std::vector<unsigned int> cur_combo = layer_fils[layer_idx];
        std::sort(cur_combo.begin(), cur_combo.end());
        cur_combo.erase(std::unique(cur_combo.begin(), cur_combo.end()), cur_combo.end());
        if (cur_combo.empty())
            continue;

        auto& ranges = filament_combo_ranges[cur_combo];
        if (ranges.empty() || ranges.back().second != layer_idx - 1)
            ranges.emplace_back(layer_idx, layer_idx);
        else
            ranges.back().second = layer_idx;
    }

    std::map<std::pair<int, int>, std::vector<unsigned int>> range_filas_map;
    for (auto& [combo, ranges] : filament_combo_ranges)
        for (auto& range : ranges)
            range_filas_map[range] = combo;

    std::set<int> used_filaments;

    // Per combo range: build the range's layer_filaments, group + refine + reorder.
    MultiNozzleUtils::NozzleStatusRecorder tool_status;
    if (io_nozzle_status) tool_status = *io_nozzle_status;

    std::vector<int>             fil_noz_map(ctx.group_info.total_filament_num, -1); // global filament -> nozzle map
    std::unordered_map<int, int> fil_first_nozzle_map;                              // filament -> first nozzle it used
    for (auto& [range, combo] : range_filas_map) {
        auto [start_layer, end_layer] = range;
        // 1. layer_filaments for this range.
        std::vector<std::vector<unsigned int>> range_layer_fils;
        range_layer_fils.reserve(end_layer - start_layer + 1);
        for (int layer_idx = start_layer; layer_idx <= end_layer; ++layer_idx)
            range_layer_fils.push_back(layer_fils[layer_idx]);
        used_filaments.insert(combo.begin(), combo.end());

        // 2. group the range.
        auto nozzle_filament_map = tool_status.get_nozzle_filament_map();
        auto group_result        = ToolOrdering::get_recommended_filament_maps(range_layer_fils, print, mode, physical_unprintables, geometric_unprintables, unprintable_volumes, nozzle_filament_map);

        // 3. re-match logical nozzles to physical nozzles by the current nozzle state.
        auto new_group_result = refine_groups_by_Nozzle_State(ctx, group_result, nozzle_filament_map);

        auto range_seq_function = [&get_custom_seq, start_layer_ = start_layer, end_layer_ = end_layer](int layer_idx, std::vector<int>& out_seq) -> bool {
            if (layer_idx <= end_layer_ - start_layer_) {
                int global_idx = start_layer_ + layer_idx;
                return get_custom_seq ? get_custom_seq(global_idx, out_seq) : false;
            }
            return false;
        };

        // 4. order the filaments within the range.
        std::vector<std::vector<unsigned int>> fils_sequences;
        reorder_filaments_for_multi_nozzle_extruder(range_layer_fils.front(), new_group_result, range_layer_fils, ctx.model_info.flush_matrix, range_seq_function,
                                                    &fils_sequences, tool_status);

        // 5. store the range result + advance the nozzle state.
        for (auto fil_id : fils_sequences.back()) {
            auto noz = new_group_result.get_nozzle_for_filament(fil_id);
            if (noz.has_value()) {
                int noz_id = noz->group_id;
                int ext_id = noz->extruder_id;

                fil_noz_map[fil_id] = noz_id;
                fil_first_nozzle_map.emplace(static_cast<int>(fil_id), noz_id);

                tool_status.set_current_extruder_id(ext_id);
                tool_status.set_nozzle_status(noz_id, fil_id, ext_id);
            }
        }

        assert(fils_sequences.size() == range_layer_fils.size());
        for (size_t layer_id = 0; layer_id < fils_sequences.size(); ++layer_id) {
            int g_layer_id                       = start_layer + static_cast<int>(layer_id);
            results[g_layer_id].fil_nozzle_match = fil_noz_map;
            results[g_layer_id].fil_order        = std::vector<int>(fils_sequences[layer_id].begin(), fils_sequences[layer_id].end());
        }
    }

    // Fill any never-assigned slot with the filament's first nozzle (or nozzle 0).
    for (auto& res : results) {
        for (int fil_id = 0; fil_id < (int) res.fil_nozzle_match.size(); fil_id++) {
            auto& noz_id = res.fil_nozzle_match[fil_id];
            if (noz_id == -1)
                noz_id = (used_filaments.count(fil_id) && fil_first_nozzle_map.count(fil_id)) ? fil_first_nozzle_map[fil_id] : 0;
        }
    }

    if (io_nozzle_status) *io_nozzle_status = tool_status;

    return results;
}

MultiNozzleUtils::LayeredNozzleGroupResult ToolOrdering::build_sequential_group_result(
    Print*                                            print,
    std::vector<std::vector<int>>                     nozzle_map_per_layer,
    const std::vector<std::vector<unsigned int>>&     layer_filaments,
    const std::vector<std::vector<unsigned int>>&     layer_sequences,
    const std::vector<unsigned int>&                  used_filaments,
    const std::vector<std::set<int>>&                 physical_unprintables,
    const std::vector<std::set<int>>&                 geometric_unprintables,
    const std::map<int, std::set<NozzleVolumeType>>&  unprintable_volumes)
{
    MultiNozzleUtils::normalize_nozzle_map_per_layer(nozzle_map_per_layer, layer_filaments);
    auto context = build_filament_group_context(print, layer_filaments, physical_unprintables, geometric_unprintables,
                                                unprintable_volumes, FilamentMapMode::fmmAutoForFlush, {});
    auto result = MultiNozzleUtils::LayeredNozzleGroupResult::create(nozzle_map_per_layer, context.nozzle_info.nozzle_list,
                                                                     used_filaments, layer_sequences);
    return result ? *result : MultiNozzleUtils::LayeredNozzleGroupResult();
}

static double snap_to_simple_fraction(double r, int max_denom = 10)
{
    double best_r = r;
    double best_err = 1.0;
    for (int q = 1; q <= max_denom; ++q) {
        int p = (int)std::round(r * q);
        if (p < 0) p = 0;
        if (p > q) p = q;
        double candidate = (double)p / q;
        double err = std::abs(candidate - r);
        if (err < best_err) {
            best_err = err;
            best_r = candidate;
        }
    }
    return best_r;
}

void ToolOrdering::resolve_mixed_filaments(const PrintConfig &config)
{
    const auto &is_mixed = config.filament_is_mixed.values;
    const auto &comp_strs = config.filament_mixed_components.values;
    const auto &ratio_strs = config.filament_mixed_sublayer_ratios.values;

    // Capture mixed slots that actually appear on layers before they are expanded to
    // physical components. Assigned-but-unused mixed slots never enter layer_tools.
    m_used_mixed_filaments.clear();
    if (has_any_mixed_filament(is_mixed)) {
        std::set<unsigned int> used;
        for (const LayerTools &lt : m_layer_tools)
            for (unsigned int ext : lt.extruders)
                if (ext < is_mixed.size() && is_mixed[ext])
                    used.insert(ext);
        m_used_mixed_filaments.assign(used.begin(), used.end());
    }

    if (!has_any_mixed_filament(is_mixed))
        return;

    const bool sublayer_enabled = config.enable_mixed_color_sublayer.value;

    struct SlotInfo {
        std::vector<unsigned int> components; // 1-based
        std::vector<double>       ratios;
        std::vector<long long>    accum;     // deficit accumulator (integer, unit: 1e-6 mm)
    };
    std::vector<SlotInfo> slots(is_mixed.size());
    for (size_t i = 0; i < is_mixed.size(); ++i) {
        if (!is_mixed[i])
            continue;
        slots[i].components = parse_mixed_components(i < comp_strs.size() ? comp_strs[i] : "");
        if (slots[i].components.size() < 2) {
            slots[i].components.clear();
            continue;
        }
        for (unsigned int cid : slots[i].components) {
            unsigned int idx0 = cid - 1;
            if (idx0 >= is_mixed.size() || (idx0 < is_mixed.size() && is_mixed[idx0])) {
                slots[i].components.clear();
                break;
            }
        }
        if (slots[i].components.empty())
            continue;
        slots[i].ratios = parse_mixed_ratios(
            i < ratio_strs.size() ? ratio_strs[i] : "", slots[i].components.size());
        if (!sublayer_enabled) {
            for (double &r : slots[i].ratios)
                r = snap_to_simple_fraction(r);
            double sum = 0;
            for (double r : slots[i].ratios) sum += r;
            if (sum > 0)
                for (double &r : slots[i].ratios) r /= sum;
        }
        slots[i].accum.assign(slots[i].components.size(), 0LL);
    }

    // Parse gradient settings per slot
    const auto &gradient_flags = config.filament_mixed_gradient.values;
    const auto &gradient_range_strs = config.filament_mixed_gradient_range.values;
    const auto &gradient_curve_strs = config.filament_mixed_gradient_curve.values;
    struct GradientInfo {
        double        start = 0.10;
        double        end_val = 0.90;
        GradientCurve curve;  // empty -> use linear (start, end_val); non-empty wins
    };
    std::vector<bool> is_gradient(is_mixed.size(), false);
    std::vector<GradientInfo> gradient_info(is_mixed.size());
    for (size_t i = 0; i < is_mixed.size(); ++i) {
        if (!is_mixed[i] || slots[i].components.size() != 2)
            continue;
        if (i >= gradient_flags.size() || !gradient_flags[i])
            continue;
        is_gradient[i] = true;
        if (i < gradient_range_strs.size() && !gradient_range_strs[i].empty()) {
            CNumericLocalesSetter c_locale_setter;
            float v0 = 0, v1 = 0;
            if (std::sscanf(gradient_range_strs[i].c_str(), "%f,%f", &v0, &v1) == 2 &&
                v0 > 0 && v0 < 1.0 && v1 > 0 && v1 < 1.0) {
                gradient_info[i].start   = v0;
                gradient_info[i].end_val = v1;
            }
        }
        if (i < gradient_curve_strs.size() && !gradient_curve_strs[i].empty())
            gradient_info[i].curve = parse_gradient_curve(gradient_curve_strs[i]);
    }

    // Pass 1: identify continuous runs for each gradient slot (Per-Run).
    // A "run" is a maximal sequence of consecutive layers where the slot appears.
    struct GradientRunInfo {
        std::vector<size_t> run_lengths;
        int                 current_run = -1;
        size_t              current_idx = 0;
        bool                prev_appeared = false;
        bool                last_absent_was_relevant = false;
    };
    std::map<unsigned int, GradientRunInfo> gradient_runs;
    for (size_t i = 0; i < is_mixed.size(); ++i)
        if (is_gradient[i]) gradient_runs[static_cast<unsigned int>(i)] = {};

    // Build per-slot sets of all layer indices where any slot-owning object has a
    // layer.  Used by gradient run detection (a gap is real only if the slot is
    // absent at a layer belonging to one of its own objects) and by calc_slot_lh
    // to keep prev_relevant_z_for_slot current even when a slot skips many layers.
    std::map<unsigned int, std::set<size_t>> slot_relevant_layers;
    for (auto &[slot_idx, obj_map] : m_mixed_object_layers) {
        for (auto &[obj, _] : obj_map) {
            auto it = m_object_all_layer_indices.find(obj);
            if (it != m_object_all_layer_indices.end())
                slot_relevant_layers[slot_idx].insert(it->second.begin(), it->second.end());
        }
    }

    if (!gradient_runs.empty()) {
        for (size_t li = 0; li < m_layer_tools.size(); ++li) {
            if (li == 0) continue;
            const auto &lt = m_layer_tools[li];
            for (auto &[slot, run] : gradient_runs) {
                bool here = std::find(lt.extruders.begin(), lt.extruders.end(), slot) != lt.extruders.end();
                if (here) {
                    bool real_gap = false;
                    if (!run.prev_appeared && !run.run_lengths.empty()) {
                        real_gap = run.last_absent_was_relevant;
                    }
                    if (run.run_lengths.empty() || real_gap)
                        run.run_lengths.push_back(0);
                    run.run_lengths.back()++;
                    run.last_absent_was_relevant = false;
                } else if (!run.run_lengths.empty()) {
                    auto rel_it = slot_relevant_layers.find(slot);
                    if (rel_it != slot_relevant_layers.end() && rel_it->second.count(li))
                        run.last_absent_was_relevant = true;
                }
                run.prev_appeared = here;
            }
        }
        for (auto &[slot, run] : gradient_runs) {
            run.current_run = -1;
            run.current_idx = 0;
            run.prev_appeared = false;
            run.last_absent_was_relevant = false;
        }
    }

    // Per-object gradient: pre-compute per-object runs (respecting Z gaps within each object).
    struct PerObjRunState {
        std::vector<size_t> run_start_offsets; // index into layer_indices where each run starts
        std::vector<size_t> run_lengths;
        int                 current_run = -1;
        size_t              current_idx = 0;
    };

    // Detect whether a gap between two consecutive gradient-slot appearances is a
    // real run break.  A gap is real only if the object has its own layer inside the
    // gap that does NOT use the gradient slot (i.e. the slot was genuinely absent).
    // Uses lower_bound to skip global indices that don't belong to the object.
    auto has_real_gap = [](size_t prev_idx, size_t cur_idx,
                           const std::set<size_t>& obj_set,
                           const std::set<size_t>& slot_set) -> bool {
        for (auto it = obj_set.lower_bound(prev_idx + 1);
             it != obj_set.end() && *it < cur_idx; ++it) {
            if (!slot_set.count(*it))
                return true;
        }
        return false;
    };

    // Segment a sorted list of layer indices into runs, using has_real_gap to decide
    // where to break.  Shared by the per-object and per-volume paths below.
    auto segment_runs = [&](const std::vector<size_t>& layer_indices,
                            const std::set<size_t>& obj_set,
                            const std::set<size_t>& slot_set) -> PerObjRunState {
        PerObjRunState st;
        for (size_t i = 0; i < layer_indices.size(); ++i) {
            bool new_run = (i == 0) ||
                           has_real_gap(layer_indices[i - 1], layer_indices[i], obj_set, slot_set);
            if (new_run) {
                st.run_start_offsets.push_back(i);
                st.run_lengths.push_back(0);
            }
            st.run_lengths.back()++;
        }
        return st;
    };

    std::map<unsigned int, std::map<const PrintObject*, PerObjRunState>> per_obj_runs;
    for (auto &[slot, obj_map] : m_mixed_object_layers) {
        if (slot >= is_gradient.size() || !is_gradient[slot])
            continue;
        for (auto &[obj, layer_indices] : obj_map) {
            sort_remove_duplicates(layer_indices);
            // Erase layer 0 — this mutation is also relied upon by the Pass 2 binary_search below.
            if (!layer_indices.empty() && layer_indices.front() == 0)
                layer_indices.erase(layer_indices.begin());

            const auto &all_obj_layers = m_object_all_layer_indices[obj];
            std::set<size_t> all_obj_set(all_obj_layers.begin(), all_obj_layers.end());
            std::set<size_t> grad_set(layer_indices.begin(), layer_indices.end());

            per_obj_runs[slot][obj] = segment_runs(layer_indices, all_obj_set, grad_set);
        }
    }

    // Per-volume gradient: mirror the per-object run-segmentation logic above for
    // m_gradient_volume_layers. When per_part_gradient is off (or no qualifying volume exists),
    // m_gradient_volume_layers is empty and per_vol_runs ends up empty too — so all subsequent
    // checks of `per_vol_runs.find(slot) != end()` will fail and the legacy per-object path
    // remains the only path taken.
    using VolumeKey = LayerTools::MixedSubLayerGroup::VolumeKey;
    std::map<unsigned int, std::map<VolumeKey, PerObjRunState>> per_vol_runs;
    for (auto &[slot, vol_map] : m_gradient_volume_layers) {
        if (slot >= is_gradient.size() || !is_gradient[slot])
            continue;
        for (auto &[vkey, layer_indices] : vol_map) {
            sort_remove_duplicates(layer_indices);
            if (!layer_indices.empty() && layer_indices.front() == 0)
                layer_indices.erase(layer_indices.begin());

            const auto &all_obj_layers = m_object_all_layer_indices[vkey.obj];
            std::set<size_t> all_obj_set(all_obj_layers.begin(), all_obj_layers.end());
            std::set<size_t> vol_grad_set(layer_indices.begin(), layer_indices.end());

            per_vol_runs[slot][vkey] = segment_runs(layer_indices, all_obj_set, vol_grad_set);
        }
    }
    // Pass 2: resolve per layer
    coordf_t prev_print_z = 0.;
    // Track last print_z per mixed slot so that layer height is computed from the
    // slot's own previous appearance, not from a global Z that may include layers
    // belonging only to other objects with different layer heights.
    std::map<unsigned int, coordf_t> prev_print_z_for_slot;
    // Track the last Z where a slot-owning object had ANY layer (regardless of
    // whether the slot was present). Used to detect genuine gaps: if the slot was
    // absent but its owner objects had layers, prev_relevant_z advances while
    // prev_print_z_for_slot stays stale. Taking the max of both gives correct lh.
    std::map<unsigned int, coordf_t> prev_relevant_z_for_slot;

    // Compute the effective layer height for a mixed slot by choosing the best
    // reference Z among: (1) the slot's own last Z, (2) the last Z where the
    // slot's owning object had any layer, (3) the global previous Z as fallback
    // when the slot appears for the first time.
    auto calc_slot_lh = [&](unsigned int ext, coordf_t print_z) -> double {
        auto slot_pz_it = prev_print_z_for_slot.find(ext);
        auto rel_pz_it  = prev_relevant_z_for_slot.find(ext);
        coordf_t base_z = prev_print_z;
        if (slot_pz_it != prev_print_z_for_slot.end()) {
            base_z = slot_pz_it->second;
            if (rel_pz_it != prev_relevant_z_for_slot.end())
                base_z = std::max(base_z, rel_pz_it->second);
        }
        double lh = print_z - base_z;
        return (lh > 0.) ? lh : 0.2;  // 0.2mm safety fallback; should not trigger in normal operation
    };

    for (LayerTools &lt : m_layer_tools) {
        size_t layer_idx = static_cast<size_t>(&lt - m_layer_tools.data());

        // Update gradient run state (skip first layer to match counting).
        if (layer_idx > 0) {
            for (auto &[slot, run] : gradient_runs) {
                bool here = std::find(lt.extruders.begin(), lt.extruders.end(), slot) != lt.extruders.end();
                if (here) {
                    if (!run.prev_appeared) {
                        if (run.last_absent_was_relevant || run.current_run < 0) {
                            run.current_run++;
                            run.current_idx = 0;
                        }
                    }
                    run.last_absent_was_relevant = false;
                } else {
                    auto rel_it = slot_relevant_layers.find(slot);
                    if (rel_it != slot_relevant_layers.end() && rel_it->second.count(layer_idx))
                        run.last_absent_was_relevant = true;
                }
                run.prev_appeared = here;
            }
        }

        std::vector<unsigned int> new_extruders;
        for (unsigned int ext : lt.extruders) {
            if (ext >= slots.size() || slots[ext].components.empty()) {
                new_extruders.push_back(ext);
                continue;
            }
            auto &s = slots[ext];

            // Skip sublayer splitting for the first layer to preserve bed adhesion.
            if (sublayer_enabled && layer_idx > 0) {
                double lh = calc_slot_lh(ext, lt.print_z);
                size_t n = s.components.size();

                std::vector<double> sub_heights;
                bool gradient_last_no_split = false;
                unsigned int gradient_last_dominant_0b = 0;
                if (is_gradient[ext] && n == 2) {
                    auto gr_it = gradient_runs.find(ext);
                    if (gr_it != gradient_runs.end() && gr_it->second.current_run >= 0 &&
                        static_cast<size_t>(gr_it->second.current_run) < gr_it->second.run_lengths.size()) {
                        auto &run  = gr_it->second;
                        size_t N   = run.run_lengths[run.current_run];
                        size_t idx = run.current_idx++;
                        double t   = (N > 0) ? (2.0 * idx + 1.0) / (2.0 * N) : 0.5;
                        // Custom curve wins over linear range when present; OFF path stays bit-identical.
                        double r1  = gradient_info[ext].curve.empty()
                                     ? (gradient_info[ext].start + (gradient_info[ext].end_val - gradient_info[ext].start) * t)
                                     : sample_gradient_curve(gradient_info[ext].curve, t);
                        double r2  = 1.0 - r1;
                        sub_heights.push_back(r1 * lh);
                        sub_heights.push_back(r2 * lh);
                        // The sublayer split path sorts components by physical ID ascending;
                        // the higher-ID component ends up on top (visible surface). If the
                        // gradient's dominant component has the lower physical ID, splitting
                        // would put the non-dominant color on the visible top surface. In
                        // that case, skip the split and print this final run-layer as pure
                        // dominant color to preserve the gradient appearance.
                        if (idx == N - 1) {
                            // When r1 == r2 (exactly 50/50), component[0] is treated as dominant.
                            size_t dominant = (r1 >= r2) ? 0 : 1;
                            unsigned int dom_0b = s.components[dominant] - 1;
                            unsigned int oth_0b = s.components[1 - dominant] - 1;
                            if (dom_0b < oth_0b) {
                                gradient_last_no_split = true;
                                gradient_last_dominant_0b = dom_0b;
                            }
                        }
                    } else {
                        for (double r : s.ratios)
                            sub_heights.push_back(r * lh);
                    }
                } else {
                    for (double r : s.ratios)
                        sub_heights.push_back(r * lh);
                }

                // Per-part gradient: when this slot has any qualifying volume, the global
                // no-split short-circuit must NOT bypass MixedSubLayerGroup creation — each
                // volume needs its own no-split decision in GCode.cpp (a per-volume "last
                // run-layer" can occur on a different layer index than the per-object one). We
                // still keep the per-object short-circuit when per_vol_runs[ext] is empty, which
                // covers the legacy path bit-identically.
                bool per_vol_active_for_slot = per_vol_runs.find(ext) != per_vol_runs.end()
                                                && !per_vol_runs[ext].empty();

                if (gradient_last_no_split && !per_vol_active_for_slot) {
                    lt.mixed_filament_resolution[ext] = gradient_last_dominant_0b;
                    new_extruders.push_back(gradient_last_dominant_0b);
                    prev_print_z_for_slot[ext] = lt.print_z;
                    continue;
                }

                LayerTools::MixedSubLayerGroup grp;
                grp.mixed_slot_0based = ext;
                grp.layer_height = lh;
                grp.is_gradient = is_gradient[ext];
                for (size_t k = 0; k < s.components.size(); ++k) {
                    unsigned int comp_0based = s.components[k] - 1;
                    grp.components_0based.push_back(comp_0based);
                }
                grp.sub_heights = sub_heights;

                // Write gradient metadata (run-aware). Both per_object_gradient and
                // per_volume_gradient are populated independently from their own run-state
                // machines; the GCode emitter chooses per-region:
                //  - tagged region (gradient_volume_id valid)  -> per_volume_gradient[{obj, vol}]
                //  - untagged region (modifier / painted / etc.) -> per_object_gradient[obj]
                // Populating both keeps the per-object run state correct even when per-volume
                // takes over for the same (slot, obj), and lets untagged geometry (which is
                // never split per-volume) keep its per-object gradient ratios.
                if (grp.is_gradient) {
                    auto vol_runs_slot_it = per_vol_runs.find(ext);
                    if (vol_runs_slot_it != per_vol_runs.end()) {
                        auto vol_slot_it = m_gradient_volume_layers.find(ext);
                        for (auto &[vkey, st] : vol_runs_slot_it->second) {
                            auto &layer_indices = vol_slot_it->second[vkey];
                            if (!std::binary_search(layer_indices.begin(), layer_indices.end(), layer_idx))
                                continue;
                            if (st.current_run < 0 ||
                                st.current_idx >= st.run_lengths[st.current_run]) {
                                st.current_run++;
                                st.current_idx = 0;
                            }
                            size_t run_N   = st.run_lengths[st.current_run];
                            size_t run_idx = st.current_idx++;
                            grp.per_volume_gradient[vkey] = {
                                run_N,
                                run_idx,
                                gradient_info[ext].start,
                                gradient_info[ext].end_val,
                                gradient_info[ext].curve,
                            };
                        }
                    }

                    auto runs_slot_it = per_obj_runs.find(ext);
                    if (runs_slot_it != per_obj_runs.end()) {
                        auto slot_it = m_mixed_object_layers.find(ext);
                        for (auto &[obj, st] : runs_slot_it->second) {
                            auto &layer_indices = slot_it->second[obj];
                            if (!std::binary_search(layer_indices.begin(), layer_indices.end(), layer_idx))
                                continue;
                            if (st.current_run < 0 ||
                                st.current_idx >= st.run_lengths[st.current_run]) {
                                st.current_run++;
                                st.current_idx = 0;
                            }
                            size_t run_N  = st.run_lengths[st.current_run];
                            size_t run_idx = st.current_idx++;
                            grp.per_object_gradient[obj] = {
                                run_N,
                                run_idx,
                                gradient_info[ext].start,
                                gradient_info[ext].end_val,
                                gradient_info[ext].curve,
                            };
                        }
                    }
                }

                if (grp.components_0based.size() > 1) {
                    unsigned int first_comp_0based = s.components[0] - 1;
                    std::vector<size_t> idx(grp.components_0based.size());
                    std::iota(idx.begin(), idx.end(), 0);
                    std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
                        return grp.components_0based[a] < grp.components_0based[b];
                    });
                    std::vector<unsigned int> sorted_comps;
                    std::vector<double> sorted_heights;
                    for (size_t i : idx) {
                        sorted_comps.push_back(grp.components_0based[i]);
                        sorted_heights.push_back(grp.sub_heights[i]);
                    }
                    grp.components_0based = std::move(sorted_comps);
                    grp.sub_heights = std::move(sorted_heights);
                    if (grp.is_gradient) {
                        for (size_t i = 0; i < grp.components_0based.size(); ++i) {
                            if (grp.components_0based[i] == first_comp_0based) {
                                grp.gradient_first_sorted_idx = static_cast<int>(i);
                                break;
                            }
                        }
                    }
                }

                for (unsigned int comp : grp.components_0based)
                    new_extruders.push_back(comp);
                lt.mixed_sub_layer_groups.push_back(std::move(grp));
                prev_print_z_for_slot[ext] = lt.print_z;
            } else {
                // Deficit Round-Robin: pick one component per layer.
                // Weight by layer height so volume ratios stay accurate
                // even with adaptive layer heights.
                double lh = calc_slot_lh(ext, lt.print_z);
                long long lh_i = std::llround(lh * 1e6);

                // For 2-component gradient on the first layer, use the gradient's
                // starting ratio instead of the configured mixing ratio so the
                // selected filament matches the gradient's "from" end.
                // Only affects the first layer; when sublayer splitting is enabled
                // (required for gradient), layers 1+ take the sublayer path and
                // do not touch the DRR accumulator.
                if (layer_idx == 0 && is_gradient[ext] && s.components.size() == 2) {
                    double r0 = gradient_info[ext].start;
                    s.accum[0] += std::llround(r0 * lh_i);
                    s.accum[1] += std::llround((1.0 - r0) * lh_i);
                } else {
                    for (size_t k = 0; k < s.ratios.size(); ++k)
                        s.accum[k] += std::llround(s.ratios[k] * lh_i);
                }
                size_t sel = 0;
                for (size_t k = 1; k < s.accum.size(); ++k)
                    if (s.accum[k] > s.accum[sel])
                        sel = k;
                s.accum[sel] -= lh_i;
                unsigned int resolved = s.components[sel] - 1;
                lt.mixed_filament_resolution[ext] = resolved;
                new_extruders.push_back(resolved);
                prev_print_z_for_slot[ext] = lt.print_z;
            }
        }
        lt.extruders = new_extruders;
        sort_remove_duplicates(lt.extruders);

        // Update prev_relevant_z: for each slot that has relevant-layer tracking,
        // advance if the current layer belongs to a slot-owning object.
        for (auto &[slot, rel_set] : slot_relevant_layers) {
            if (rel_set.count(layer_idx))
                prev_relevant_z_for_slot[slot] = lt.print_z;
        }

        prev_print_z = lt.print_z;
    }
}

// Reorders the extruders of each layer so that the components of a mixed group print in the group's order.
static void order_mixed_components(std::vector<LayerTools> &layer_tools)
{
    for (LayerTools &lt : layer_tools) {
        if (lt.mixed_sub_layer_groups.empty())
            continue;

        // Build a set of extruders present in lt.extruders for fast lookup.
        std::set<unsigned int> ext_set(lt.extruders.begin(), lt.extruders.end());

        // 1. Build DAG from mixed group constraints.
        //    For each group [c0, c1, c2, ...], add edges c0->c1, c1->c2, ...
        //    Only between components that are both present in lt.extruders.
        //    Use an edge set to avoid duplicate edges inflating in-degree.
        std::map<unsigned int, std::vector<unsigned int>> adj;
        std::map<unsigned int, int> in_degree;
        std::set<std::pair<unsigned int, unsigned int>> edge_set;

        for (unsigned int ext : lt.extruders)
            in_degree[ext] = 0;

        for (const auto &grp : lt.mixed_sub_layer_groups) {
            for (size_t i = 0; i + 1 < grp.components_0based.size(); ++i) {
                unsigned int a = grp.components_0based[i];
                unsigned int b = grp.components_0based[i + 1];
                if (!ext_set.count(a) || !ext_set.count(b))
                    continue;
                if (edge_set.insert({a, b}).second) {
                    adj[a].push_back(b);
                    in_degree[b] += 1;
                }
            }
        }

        // 2. Record original position (from flush optimizer) as priority.
        std::map<unsigned int, size_t> orig_pos;
        for (size_t i = 0; i < lt.extruders.size(); ++i)
            orig_pos[lt.extruders[i]] = i;

        // 3. Kahn's topological sort with priority queue (prefer original position).
        auto cmp = [&orig_pos](unsigned int lhs, unsigned int rhs) {
            return orig_pos[lhs] > orig_pos[rhs]; // min-heap by orig_pos
        };
        std::priority_queue<unsigned int, std::vector<unsigned int>, decltype(cmp)> pq(cmp);

        for (unsigned int ext : lt.extruders) {
            if (in_degree[ext] == 0)
                pq.push(ext);
        }

        std::vector<unsigned int> ordered;
        ordered.reserve(lt.extruders.size());
        while (!pq.empty()) {
            unsigned int ext = pq.top();
            pq.pop();
            ordered.push_back(ext);
            if (auto it = adj.find(ext); it != adj.end()) {
                for (unsigned int next : it->second) {
                    if (--in_degree[next] == 0)
                        pq.push(next);
                }
            }
        }

        // Safety: if topological sort didn't produce all elements, keep original order.
        if (ordered.size() != lt.extruders.size())
            ordered = lt.extruders;

        // 4. Verify: every mixed group's component order is preserved as subsequence.
        for (const auto &grp : lt.mixed_sub_layer_groups) {
            size_t prev_pos = 0;
            bool valid = true;
            for (unsigned int c : grp.components_0based) {
                if (!ext_set.count(c))
                    continue;
                auto it = std::find(ordered.begin() + prev_pos, ordered.end(), c);
                if (it == ordered.end()) { valid = false; break; }
                prev_pos = (it - ordered.begin()) + 1;
            }
            assert(valid && "enforce_mixed_component_order: mixed group subsequence violated");
            (void)valid;
        }

        lt.extruders = ordered;
    }
}

void ToolOrdering::enforce_mixed_component_order()
{
    order_mixed_components(m_layer_tools);
}

// Declared in ToolOrdering.hpp (exposed for unit testing).
std::vector<unsigned int> parse_cyclic_order(const std::string& str, unsigned int number_of_extruders)
{
    std::vector<unsigned int> order;
    for (const std::string& token : split_string(str, ',')) {
        try {
            size_t pos      = 0;
            int    filament = std::stoi(token, &pos); // stoi skips leading whitespace by itself
            // stoi stops at the first non-digit, so "2x" would parse as 2. Require the whole token to be
            // consumed (bar trailing whitespace) to drop it like any other garbage.
            if (token.find_first_not_of(" \t\r\n", pos) != std::string::npos)
                continue;
            if (filament >= 1 && (unsigned int)filament <= number_of_extruders
                && std::find(order.begin(), order.end(), (unsigned int)(filament - 1)) == order.end())
                order.emplace_back((unsigned int)(filament - 1));
        } catch (const std::exception&) {
            // Not a number, ignore it.
        }
    }
    return order;
}

// The place of a filament in the cyclic sequence: its position in cyclic_order, or after the listed
// filaments in ascending order.
static size_t cyclic_rank(const std::vector<unsigned int>& cyclic_order, unsigned int filament)
{
    const auto it = std::find(cyclic_order.begin(), cyclic_order.end(), filament);
    return it != cyclic_order.end() ? size_t(it - cyclic_order.begin()) : cyclic_order.size() + filament;
}

// Orders the filaments of the given layers by toolhead. A toolhead takes the best cyclic rank among the
// used filaments it is fed, so its place does not change on layers missing some of them. The sort is
// stable, keeping the order of each toolhead's own filaments.
static void sort_layers_by_toolhead(std::vector<std::vector<unsigned int>>& filament_sequences, const std::vector<size_t>& layers,
                                    const std::vector<int>& filament_toolheads, const std::vector<unsigned int>& used_filaments,
                                    const std::vector<unsigned int>& cyclic_order)
{
    if (layers.empty())
        return;
    std::map<int, size_t> toolhead_rank;
    for (unsigned int filament : used_filaments) {
        const size_t rank     = cyclic_rank(cyclic_order, filament);
        size_t      &best_rank = toolhead_rank.try_emplace(filament_toolheads[filament], rank).first->second;
        best_rank              = std::min(best_rank, rank);
    }
    for (size_t layer : layers)
        std::stable_sort(filament_sequences[layer].begin(), filament_sequences[layer].end(),
                         [&toolhead_rank, &filament_toolheads](unsigned int lhs, unsigned int rhs) {
                             return toolhead_rank.at(filament_toolheads[lhs]) < toolhead_rank.at(filament_toolheads[rhs]);
                         });
}

void ToolOrdering::reorder_extruders_for_minimum_flush_volume(bool reorder_first_layer)
{
    m_filament_sequence_on_toolheads = nullptr;

    const PrintConfig* print_config = m_print_config_ptr;
    if (!print_config && m_print_object_ptr) {
        print_config = &(m_print_object_ptr->print()->config());
    }

    if (!print_config || m_layer_tools.empty())
        return;

    const unsigned int number_of_extruders = (unsigned int)(print_config->filament_colour.values.size() + EPSILON);

    using FlushMatrix = std::vector<std::vector<float>>;
    size_t             nozzle_nums = print_config->nozzle_diameter.values.size();
    const auto wipe_tower_type = m_print->wipe_tower_type();

    std::vector<FlushMatrix> nozzle_flush_mtx;
    for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(print_config->flush_volumes_matrix.values, nozzle_id, nozzle_nums)));
        std::vector<std::vector<float>> wipe_volumes;
        // A single extruder multi-material printer flushes these volumes at each change, in the prime tower or by the firmware from the flush length.
        if (print_config->single_extruder_multi_material || wipe_tower_type == WipeTowerType::Type1 || m_print->flushes_per_toolhead()) {
            for (unsigned int i = 0; i < number_of_extruders; ++i)
                wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));
        } else {
            // populate wipe_volumes with prime_volume
            for (unsigned int i = 0; i < number_of_extruders; ++i)
                wipe_volumes.push_back(std::vector<float>(number_of_extruders, print_config->prime_volume));
        }
        nozzle_flush_mtx.emplace_back(wipe_volumes);
    }

    // Fast purge mode uses flush_multiplier_fast; Default is inert.
    auto flush_multiplies = (print_config->prime_volume_mode == PrimeVolumeMode::pvmFast) ? print_config->flush_multiplier_fast.values
                                                                                          : print_config->flush_multiplier.values;
    flush_multiplies.resize(nozzle_nums, 1);
    for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
        for (auto& vec : nozzle_flush_mtx[nozzle_id]) {
            for (auto& v : vec)
                v *= flush_multiplies[nozzle_id];
        }
    }

    std::vector<int>filament_maps(number_of_extruders, 0);
    FilamentMapMode map_mode = FilamentMapMode::fmmAutoForFlush;

    std::vector<std::vector<unsigned int>> layer_filaments;
    for (auto& lt : m_layer_tools) {
        layer_filaments.emplace_back(lt.extruders);
    }

    std::vector<unsigned int> used_filaments = collect_sorted_used_filaments(layer_filaments);

    std::vector<std::set<int>>geometric_unprintables = m_print->get_geometric_unprintable_filaments();

    // Unprintable sets are keyed by filament id, but a mixed-color slot is virtual: what actually
    // reaches the nozzle are its components. Expand the slot to those components so a geometric
    // restriction is applied to the filaments really being printed. No-op without mixed filaments.
    {
        const auto &is_mixed  = m_print->config().filament_is_mixed.values;
        const auto &comp_strs = m_print->config().filament_mixed_components.values;
        if (has_any_mixed_filament(is_mixed))
            expand_mixed_slots_in_unprintables(geometric_unprintables, is_mixed, comp_strs);
    }

    std::vector<std::set<int>>physical_unprintables = m_print->get_physical_unprintable_filaments(used_filaments);
    auto filament_unprintable_volumes = m_print->get_filament_unprintable_flow(used_filaments);

    filament_maps = m_print->get_filament_maps();
    map_mode = m_print->get_filament_map_mode();

    // Grouping now yields a nozzle-aware LayeredNozzleGroupResult; the
    // extruder-level filament_maps that feeds the ordering/stats below is derived from it.
    MultiNozzleUtils::LayeredNozzleGroupResult grouping_result;

    // The custom-sequence machinery is built before the grouping decision so both the static reorder
    // and the dynamic per-layer plan can share it. Pure local setup (no dependency on the
    // grouping result), so hoisting it above the branch does not change the static path's output.
    std::vector<std::vector<unsigned int>>filament_sequences;
    std::vector<unsigned int>filament_lists(number_of_extruders);
    std::iota(filament_lists.begin(), filament_lists.end(), 0);

    std::vector<LayerPrintSequence> other_layers_seqs;
    const ConfigOptionInts* other_layers_print_sequence_op = print_config->option<ConfigOptionInts>("other_layers_print_sequence");
    const ConfigOptionInt* other_layers_print_sequence_nums_op = print_config->option<ConfigOptionInt>("other_layers_print_sequence_nums");
    if (other_layers_print_sequence_op && other_layers_print_sequence_nums_op) {
        const std::vector<int>& print_sequence = other_layers_print_sequence_op->values;
        int                     sequence_nums = other_layers_print_sequence_nums_op->value;
        other_layers_seqs = get_other_layers_print_sequence(sequence_nums, print_sequence);
    }

    std::vector<unsigned int>first_layer_filaments;
    if (!m_layer_tools.empty())
        first_layer_filaments = m_layer_tools[0].extruders;

    const bool use_cyclic_ordering =
        (print_config->toolchange_ordering == ToolChangeOrderingType::Cyclic);

    // By default the first layer keeps its adhesion-optimized order (and any custom first layer
    // sequence); the cyclic sequence is only forced onto it when the user opts in.
    const bool cyclic_first_layer = use_cyclic_ordering && print_config->toolchange_cyclic_first_layer.value;

    // Optional user defined cyclic sequence, given as 1-based filament numbers ("3,2,1,4"). Filaments
    // missing from it keep their ascending order after the listed ones, so a partial or bogus entry
    // still yields the default cyclic order.
    const std::vector<unsigned int> cyclic_order =
        use_cyclic_ordering ? parse_cyclic_order(print_config->toolchange_cyclic_order.value, number_of_extruders)
                            : std::vector<unsigned int>();

    // Reorder a layer's filaments (0-based) for cyclic ordering: ascending by default, or following the
    // user defined sequence when one was given. Filaments absent from the sequence keep ascending order
    // after the listed ones.
    auto apply_cyclic_order = [&cyclic_order](std::vector<unsigned int>& filaments) {
        std::sort(filaments.begin(), filaments.end(), [&cyclic_order](unsigned int lhs, unsigned int rhs) {
            return cyclic_rank(cyclic_order, lhs) < cyclic_rank(cyclic_order, rhs);
        });
    };

    // The sequence the user forced onto a layer: the decided first layer or an other_layers_print_sequence range.
    // other_layers_seq: the layer_idx and extruder_idx are base on 1
    auto get_forced_seq = [&other_layers_seqs, &reorder_first_layer, &first_layer_filaments, cyclic_first_layer, &apply_cyclic_order](int layer_idx, std::vector<int>& out_seq) -> bool {
        if (!reorder_first_layer && layer_idx == 0) {
            // The first layer tool order is already decided (adhesion-optimized, plus any custom first
            // layer sequence). Only override it with the cyclic sequence when the user opted in.
            std::vector<unsigned int> ordered = first_layer_filaments;
            if (cyclic_first_layer)
                apply_cyclic_order(ordered);
            out_seq.resize(ordered.size());
            std::transform(ordered.begin(), ordered.end(), out_seq.begin(), [](auto item) {return int(item) + 1; });
            return true;
        }
        for (size_t idx = other_layers_seqs.size() - 1; idx != size_t(-1); --idx) {
            const auto& other_layers_seq = other_layers_seqs[idx];
            if (layer_idx + 1 >= other_layers_seq.first.first && layer_idx + 1 <= other_layers_seq.first.second) {
                out_seq = other_layers_seq.second;
                return true;
            }
        }
        return false;
        };

    // Whether the cyclic sequence applies to a layer the user did not force. The first layer is not
    // forced only on the reorder_first_layer path; skip it unless the user asked for cyclic order on
    // it, so it keeps the default flush ordering.
    auto is_cyclic_layer = [use_cyclic_ordering, cyclic_first_layer, &layer_filaments](int layer_idx) {
        return use_cyclic_ordering && layer_idx >= 0 && (layer_idx != 0 || cyclic_first_layer) && size_t(layer_idx) < layer_filaments.size();
    };

    auto get_custom_seq = [&get_forced_seq, &is_cyclic_layer, &layer_filaments, &apply_cyclic_order](int layer_idx, std::vector<int>& out_seq) -> bool {
        if (get_forced_seq(layer_idx, out_seq))
            return true;

        if (is_cyclic_layer(layer_idx)) {
            std::vector<unsigned int> ordered = layer_filaments[size_t(layer_idx)];
            apply_cyclic_order(ordered);
            out_seq.resize(ordered.size());
            std::transform(ordered.begin(), ordered.end(), out_seq.begin(), [](auto item) { return int(item) + 1; });
            return true;
        }

        return false;
        };

    // Dynamic (per-layer filament-selector) regroup. is_dynamic_group_reorder()
    // gates on enable_filament_dynamic_map (unset on every current profile), so this is closed for the
    // whole shipping fleet AND H2C static mode — the static branch below is the only one they take, so
    // their g-code is byte-identical. Only an H2C profile that enables the selector opens this branch.
    const bool dynamic_reorder = m_print && m_print->is_dynamic_group_reorder();
    // Orca: there is no is_sequential_print() helper, so the not-sequential check is mirrored with
    // the same predicate the static by-object gate below uses. Sequential prints (with more than
    // one object) publish and write back from the by-object branch in Print::process instead of
    // from each per-object ordering.
    const bool not_sequential = print_config->print_sequence != PrintSequence::ByObject ||
                                (m_print && m_print->objects().size() == 1);

    if (dynamic_reorder) {
        // Build the grouping context, plan per-combo-range nozzle maps + filament orders, then wrap the
        // per-layer maps in a selector (4-arg create) result — which sets support_dynamic_nozzle_map and
        // lights the GCode per-layer hotend/nozzle placeholders. filament_sequences is produced here, so
        // the static reorder below is skipped for this branch.
        auto grouping_context = build_filament_group_context(m_print, layer_filaments, physical_unprintables, geometric_unprintables, filament_unprintable_volumes, FilamentMapMode::fmmAutoForFlush,
                                                             m_initial_nozzle_status.get_nozzle_filament_map());
        // The time estimator's per-extruder print times are global and do not apply to per-range
        // grouping.
        grouping_context.speed_info.group_with_time = false;

        m_nozzle_status = m_initial_nozzle_status;
        auto dynamic_plan_res = plan_filament_mapping_and_order_by_combo_ranges(m_print, grouping_context, get_custom_seq, FilamentMapMode::fmmAutoForFlush,
                                                                                physical_unprintables, geometric_unprintables, filament_unprintable_volumes, &m_nozzle_status);

        std::vector<std::vector<int>> nozzle_map_per_layer;
        for (auto& res : dynamic_plan_res) {
            filament_sequences.emplace_back(cast<unsigned int>(res.fil_order));
            nozzle_map_per_layer.emplace_back(res.fil_nozzle_match);
        }

        auto result   = MultiNozzleUtils::LayeredNozzleGroupResult::create(nozzle_map_per_layer, grouping_context.nozzle_info.nozzle_list, used_filaments, filament_sequences);
        grouping_result = result ? *result : MultiNozzleUtils::LayeredNozzleGroupResult();

        // Derive the extruder-level map for the stats path; the write-back resolves the
        // per-variant slots from the full grouping result itself.
        std::vector<int> derived_maps = grouping_result.get_extruder_map(false); // 1-based
        if (!derived_maps.empty()) {
            filament_maps = derived_maps;
            // A sequential per-object plan must not write its own map: the objects' plans are
            // stitched print-wide afterwards and written back once from there.
            if (not_sequential)
                m_print->update_to_config_by_nozzle_group_result(grouping_result);
        }
        std::transform(filament_maps.begin(), filament_maps.end(), filament_maps.begin(), [](int value) { return value - 1; });
    }
    // only check and map in sequence mode, in by object mode, we check the map in print.cpp
    else if (print_config->print_sequence != PrintSequence::ByObject || m_print->objects().size() == 1) {
        grouping_result = ToolOrdering::get_recommended_filament_maps(layer_filaments, m_print, map_mode, physical_unprintables, geometric_unprintables, filament_unprintable_volumes);
        std::vector<int> derived_maps = grouping_result.get_extruder_map(false); // 1-based extruder map

        if (map_mode < FilamentMapMode::fmmManual) {
            if (derived_maps.empty())
                return;
            filament_maps = derived_maps;
        } else if (!derived_maps.empty()) {
            // Manual modes: the result mirrors the user's config map; adopt it for consistency.
            filament_maps = derived_maps;
        }
        // A mixed rack map is an input. Keep its Auto entries for the next apply and expose
        // the resolved slots through the print-wide grouping, as sequential prints do.
        if (!derived_maps.empty() && !(map_mode == fmmNozzleManual && print_config->multi_nozzle_diameter_mode.value)) {
            // Orca: the config maps are the merge base; fall back to a synthesized base when no
            // producer sized them to the filament count (CLI runs until the per-filament
            // synthesis lands there), where indexing per filament would run out of bounds.
            std::vector<int> base_filament_map = print_config->filament_map.values;
            if (base_filament_map.size() != derived_maps.size())
                base_filament_map.assign(derived_maps.size(), 1);
            std::vector<int> base_volume_map = print_config->filament_volume_map.values;
            if (base_volume_map.size() != derived_maps.size())
                base_volume_map.assign(derived_maps.size(), (int)nvtStandard);
            m_print->update_filament_maps_to_config(FilamentGroupUtils::update_used_filament_values(base_filament_map, derived_maps, used_filaments),
                                                    FilamentGroupUtils::update_used_filament_values(base_volume_map, grouping_result.get_volume_map(), used_filaments),
                                                    grouping_result.get_nozzle_map());
        }
        std::transform(filament_maps.begin(), filament_maps.end(), filament_maps.begin(), [](int value) { return value - 1; });

        if (m_print->filament_map_assigns_tools())
        check_filament_printable_after_group(used_filaments, filament_maps, print_config);
    }
    else {
        // by-object: grouping was decided in Print.cpp; just wrap the (0-based) config map.
        std::transform(filament_maps.begin(), filament_maps.end(), filament_maps.begin(), [](int value) {return value - 1; });
        // Reuse the print-wide solution so different objects cannot rematch the same spool.
        const auto resolved = m_print->get_layered_nozzle_group_result();
        if (resolved && map_mode == fmmNozzleManual && print_config->multi_nozzle_diameter_mode.value)
            grouping_result = *resolved;
        else
            grouping_result = build_group_result_from_map(*print_config, *m_print->topology(), filament_maps, used_filaments, &m_print->full_print_config());
    }

    // The grouping result comes from the nozzle-centric engine. For single-nozzle-per-extruder printers
    // (incl. H2D) each filament resolves to nozzle_id == extruder_id, so GCode's static hotend/nozzle
    // placeholders are unchanged; H2C/A2L resolve to a nozzle-granular result (dynamic mode
    // resolves per-layer). GCode consumes this via Print::get_layered_nozzle_group_result().
    m_nozzle_group_result = grouping_result;
    if (m_print != nullptr)
        m_nozzle_group_result.set_handle_nozzle_as_extruder(m_print->config().handle_hotend_as_extruder.value);
    // Orca: the ToolOrdering member is stored unconditionally, but the Print-level store is gated
    // behind the not-sequential check hoisted above.
    if (m_print != nullptr && not_sequential)
        m_print->set_nozzle_group_result(std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(m_nozzle_group_result));

    auto maps_without_group = filament_maps;
    for (auto& item : maps_without_group)
        item = 0;

    // A toolhead that flushes when it changes between its own filaments orders the filaments it prints, and so does
    // a rack printer's toolhead, which swaps hotends. Only when every used filament has a nozzle, as the reorder
    // drops a filament without one from its layer.
    const bool has_nozzle_rack    = m_print->topology()->has_nozzle_rack();
    const bool order_by_slot      = has_nozzle_rack && print_config->handle_hotend_as_extruder.value;
    const bool orders_by_toolhead = !dynamic_reorder && (m_print->flushes_per_toolhead() || has_nozzle_rack) &&
                                    std::all_of(used_filaments.begin(), used_filaments.end(), [&grouping_result](unsigned int filament) {
                                        return grouping_result.get_nozzle_for_filament(int(filament), -1).has_value();
                                    });

    // The dynamic branch produced filament_sequences itself (per-layer selector plan); only the static
    // path needs the extruder-map flush reorder here.
    if (orders_by_toolhead && order_by_slot) {
        // H3C and P3C start with the last hotend used, then visit the remaining slots in ascending order.
        // H2C keeps the cyclic rack order in the general toolhead path below.
        reorder_filaments_for_multi_nozzle_extruder(filament_lists, grouping_result, layer_filaments, nozzle_flush_mtx, get_custom_seq,
                                                    &filament_sequences, {}, order_by_slot);
    } else if (orders_by_toolhead) {
        // To reduce purge, a cyclic layer keeps only its toolhead order cyclic: each toolhead orders its
        // own filaments for flush, starting with the one it holds.
        const bool reduce_purge = use_cyclic_ordering && print_config->toolchange_cyclic_reduce_purge.value;
        std::map<int, std::vector<int>> custom_sequences;
        std::vector<size_t> toolhead_sorted_layers;
        for (size_t layer = 0; layer < layer_filaments.size(); ++layer) {
            if (std::vector<int> sequence; reduce_purge ? get_forced_seq(int(layer), sequence) : get_custom_seq(int(layer), sequence))
                custom_sequences.emplace(int(layer), std::move(sequence));
            else if (reduce_purge && is_cyclic_layer(int(layer)))
                toolhead_sorted_layers.push_back(layer);
        }
        const auto custom_sequence = [custom_sequences = std::move(custom_sequences)](int layer, std::vector<int> &sequence) {
            const auto it = custom_sequences.find(layer);
            if (it == custom_sequences.end())
                return false;
            sequence = it->second;
            return true;
        };
        reorder_filaments_for_multi_nozzle_extruder(filament_lists, grouping_result, layer_filaments, nozzle_flush_mtx, custom_sequence, &filament_sequences);
        sort_layers_by_toolhead(filament_sequences, toolhead_sorted_layers, filament_maps, used_filaments, cyclic_order);

        // The mixed groups of every layer, for order_mixed_components(). Empty when no layer has one.
        std::vector<LayerTools> mixed_layers;
        if (std::any_of(m_layer_tools.begin(), m_layer_tools.end(), [](const LayerTools &lt) { return !lt.mixed_sub_layer_groups.empty(); }))
            for (const LayerTools &lt : m_layer_tools) {
                mixed_layers.emplace_back(lt.print_z);
                for (const LayerTools::MixedSubLayerGroup &group : lt.mixed_sub_layer_groups)
                    mixed_layers.back().mixed_sub_layer_groups.push_back({ group.mixed_slot_0based, group.components_0based });
            }
        // The same ordering for other toolheads of the filaments, which the lane layout advice compares.
        m_filament_sequence_on_toolheads = [print_config, filament_lists, layer_filaments, nozzle_flush_mtx, used_filaments, filament_maps,
                                            custom_sequence, toolhead_sorted_layers, cyclic_order, topology = m_print->topology(),
                                            mixed_layers = std::move(mixed_layers)](const std::vector<int> &toolhead_of_filament) {
            std::vector<int> filament_extruders = filament_maps; // 0-based
            for (size_t filament = 0; filament < std::min(filament_extruders.size(), toolhead_of_filament.size()); ++filament)
                filament_extruders[filament] = toolhead_of_filament[filament] - 1;
            std::vector<std::vector<unsigned int>> sequences;
            reorder_filaments_for_multi_nozzle_extruder(filament_lists, build_group_result_from_map(*print_config, *topology, filament_extruders, used_filaments),
                                                        layer_filaments, nozzle_flush_mtx, custom_sequence, &sequences);
            sort_layers_by_toolhead(sequences, toolhead_sorted_layers, filament_extruders, used_filaments, cyclic_order);
            std::vector<LayerTools> ordered_layers = mixed_layers;
            for (size_t layer = 0; layer < ordered_layers.size(); ++layer)
                ordered_layers[layer].extruders = std::move(sequences[layer]);
            order_mixed_components(ordered_layers);
            for (size_t layer = 0; layer < ordered_layers.size(); ++layer)
                sequences[layer] = std::move(ordered_layers[layer].extruders);
            std::vector<unsigned int> filament_sequence;
            for (const std::vector<unsigned int> &layer_sequence : sequences)
                filament_sequence.insert(filament_sequence.end(), layer_sequence.begin(), layer_sequence.end());
            return filament_sequence;
        };
    } else if (!dynamic_reorder) {
        reorder_filaments_for_minimum_flush_volume(
            filament_lists,
            m_print->filament_map_assigns_tools() ? filament_maps : maps_without_group, // otherwise all filaments are ordered as one group
            layer_filaments,
            nozzle_flush_mtx,
            get_custom_seq,
            &filament_sequences
        );
    }

    // The three-mode flush-stat caches are now computed from the nozzle-aware grouping result via the
    // nozzle-aware calc_filament_change_info_by_toolorder. Stats are GUI-only (surfaced by
    // get_filament_change_stats for the mode comparison); they never feed g-code, so this block is
    // byte-inert. For single-nozzle-per-extruder printers (H2D/X1/...) nozzle_id == extruder_id, so
    // every cached value equals the extruder-level stats.
    auto curr_flush_info = calc_filament_change_info_by_toolorder(print_config, grouping_result, nozzle_flush_mtx, filament_sequences);
    if (nozzle_nums <= 1)
        m_stats_by_single_extruder = curr_flush_info;
    else {
        m_stats_by_multi_extruder_curr = curr_flush_info;
        if (map_mode == fmmAutoForFlush)
            m_stats_by_multi_extruder_best = curr_flush_info;
    }

    // in multi extruder mode, collect data under the other modes (for the GUI mode comparison)
    if (nozzle_nums > 1) {
        // always calculate the info as if a single extruder were used
        {
            std::vector<std::vector<unsigned int>> single_extruder_sequences;
            reorder_filaments_for_minimum_flush_volume(
                filament_lists,
                maps_without_group,
                layer_filaments,
                nozzle_flush_mtx,
                get_custom_seq,
                &single_extruder_sequences
            );
            // One logical nozzle (extruder 0, nozzle 0); every filament resolves to it.
            // diameter/volume_type are unused by the stat calc.
            MultiNozzleUtils::NozzleInfo single_nozzle;
            single_nozzle.volume_type = NozzleVolumeType::nvtStandard;
            single_nozzle.extruder_id = 0;
            single_nozzle.group_id    = 0;
            auto single_result = MultiNozzleUtils::LayeredNozzleGroupResult::create(maps_without_group, {single_nozzle}, used_filaments);
            if (single_result)
                m_stats_by_single_extruder = calc_filament_change_info_by_toolorder(print_config, *single_result, nozzle_flush_mtx, single_extruder_sequences);
        }
        // if not already in best-for-flush mode, also calculate the info under best-for-flush grouping
        if (map_mode != fmmAutoForFlush)
        {
            std::vector<std::vector<unsigned int>> best_sequences;
            if (dynamic_reorder) {
                // When the filament selector is active the "best" plan
                // is the per-combo-range dynamic regroup, computed over a *copy* of the initial nozzle
                // status so it cannot perturb the chosen m_nozzle_status / primary result. NOTE:
                // is_dynamic_group_reorder() implies filament_map_mode == fmmAutoForFlush, contradicting
                // this map_mode != fmmAutoForFlush guard, so this sub-branch is unreachable under the
                // current predicate. It is provably inert.
                auto best_context = build_filament_group_context(m_print, layer_filaments, physical_unprintables, geometric_unprintables, filament_unprintable_volumes, FilamentMapMode::fmmAutoForFlush,
                                                                 m_initial_nozzle_status.get_nozzle_filament_map());
                best_context.speed_info.group_with_time = false;
                MultiNozzleUtils::NozzleStatusRecorder best_nozzle_status = m_initial_nozzle_status;
                auto best_plan = plan_filament_mapping_and_order_by_combo_ranges(m_print, best_context, get_custom_seq, FilamentMapMode::fmmAutoForFlush,
                                                                                 physical_unprintables, geometric_unprintables, filament_unprintable_volumes, &best_nozzle_status);
                std::vector<std::vector<int>> best_nozzle_map_per_layer;
                for (auto& res : best_plan) {
                    best_sequences.emplace_back(cast<unsigned int>(res.fil_order));
                    best_nozzle_map_per_layer.emplace_back(res.fil_nozzle_match);
                }
                auto best_result = MultiNozzleUtils::LayeredNozzleGroupResult::create(best_nozzle_map_per_layer, best_context.nozzle_info.nozzle_list, used_filaments, best_sequences);
                if (best_result)
                    m_stats_by_multi_extruder_best = calc_filament_change_info_by_toolorder(print_config, *best_result, nozzle_flush_mtx, best_sequences);
            }
            else {
                // Best-for-flush grouping (nozzle-aware result). The extruder-level map fed to the flush
                // reorder is derived exactly as before, so best_sequences (and the flush weight) are
                // identical; only flush_filament_change_count is now charged per physical nozzle.
                auto best_group_result = get_recommended_filament_maps(layer_filaments, m_print, fmmAutoForFlush, physical_unprintables, geometric_unprintables, filament_unprintable_volumes);
                std::vector<int> best_maps = best_group_result.get_extruder_map();
                reorder_filaments_for_minimum_flush_volume(
                    filament_lists,
                    best_maps,
                    layer_filaments,
                    nozzle_flush_mtx,
                    get_custom_seq,
                    &best_sequences
                );
                m_stats_by_multi_extruder_best = calc_filament_change_info_by_toolorder(print_config, best_group_result, nozzle_flush_mtx, best_sequences);
            }
        }
    }

    for (size_t i = 0; i < filament_sequences.size(); ++i)
        m_layer_tools[i].extruders = std::move(filament_sequences[i]);
}
// Layers are marked for infinite skirt aka draft shield. Not all the layers have to be printed.
void ToolOrdering::mark_skirt_layers(const PrintConfig &config, coordf_t max_layer_height)
{
    if (m_layer_tools.empty())
        return;

    size_t i = 0;
    if (m_layer_tools.front().extruders.empty()) {
        // Multi nozzle diameter: when every bed band is merged, the first grid layers print nothing and the skirt
        // starts with the first band top instead.
        if (m_print != nullptr && m_print->uses_multiple_nozzle_diameters())
            while (i < m_layer_tools.size() && m_layer_tools[i].extruders.empty())
                ++ i;
        if (i == 0 || i == m_layer_tools.size()) {
            // Empty first layer, no skirt will be printed.
            //FIXME throw an exception?
            return;
        }
    }

    for (;;) {
        m_layer_tools[i].has_skirt = true;
        size_t j = i + 1;
        for (; j < m_layer_tools.size() && ! m_layer_tools[j].has_object; ++ j);
        // i and j are two successive layers printing an object.
        if (j == m_layer_tools.size())
            // Don't print skirt above the last object layer.
            break;
        // Mark some printing intermediate layers as having skirt.
        double last_z = m_layer_tools[i].print_z;
        for (size_t k = i + 1; k < j; ++ k) {
            if (m_layer_tools[k + 1].print_z - last_z > max_layer_height + EPSILON) {
                // Layer k is the last one not violating the maximum layer height.
                // Don't extrude skirt on empty layers.
                while (m_layer_tools[k].extruders.empty())
                    -- k;
                if (m_layer_tools[k].has_skirt) {
                    // Skirt cannot be generated due to empty layers, there would be a missing layer in the skirt.
                    //FIXME throw an exception?
                    break;
                }
                m_layer_tools[k].has_skirt = true;
                last_z = m_layer_tools[k].print_z;
            }
        }
        i = j;
    }
}

// Assign a pointer to a custom G-code to the respective ToolOrdering::LayerTools.
// Ignore color changes, which are performed on a layer and for such an extruder, that the extruder will not be printing above that layer.
// If multiple events are planned over a span of a single layer, use the last one.

// BBS: replace model custom gcode with current plate custom gcode
static CustomGCode::Info custom_gcode_per_print_z;
void ToolOrdering::assign_custom_gcodes(const Print &print)
{
	// Only valid for non-sequential print.
	assert(print.config().print_sequence == PrintSequence::ByLayer);

    custom_gcode_per_print_z = CustomGCode::effective_custom_gcodes(print.model().get_curr_plate_custom_gcodes(), print.full_print_config());
    std::vector<CustomGCode::Item> &gcodes = custom_gcode_per_print_z.gcodes;
    gcodes = this->codes_on_layers(std::move(gcodes));
    const auto in_layer = std::stable_partition(gcodes.begin(), gcodes.end(), [](const CustomGCode::Item &item) { return ! item.position; });
    for (LayerTools &lt : m_layer_tools)
        lt.in_layer_codes.clear();
    for (auto it = in_layer; it != gcodes.end(); ++ it) {
        LayerTools *lt = this->layer_of_code(*it);
        if (lt == nullptr)
            continue;
        if (it->type == CustomGCode::ToolChange) {
            // Only the changes that the layer was planned with.
            const size_t change = 1 + std::count_if(lt->in_layer_codes.begin(), lt->in_layer_codes.end(),
                [](const CustomGCode::Item &code) { return code.type == CustomGCode::ToolChange; });
            if (change >= lt->in_layer_extruders.size() || lt->in_layer_extruders[change] != in_layer_extruder(*it, print.config()))
                continue;
        }
        lt->in_layer_codes.emplace_back(std::move(*it));
    }
    gcodes.erase(in_layer, gcodes.end());
	if (custom_gcode_per_print_z.gcodes.empty())
		return;

    // BBS
	auto 						num_filaments = unsigned(print.config().filament_diameter.size());
	CustomGCode::Mode 			mode          =
		(num_filaments == 1) ? CustomGCode::SingleExtruder :
		print.object_extruders().size() == 1 ? CustomGCode::MultiAsSingle : CustomGCode::MultiExtruder;
    CustomGCode::Mode           model_mode    = print.model().get_curr_plate_custom_gcodes().mode;
	std::vector<unsigned char> 	extruder_printing_above(num_filaments, false);
	auto 						custom_gcode_it = custom_gcode_per_print_z.gcodes.rbegin();
	// Tool changes and color changes will be ignored, if the model's tool/color changes were entered in mm mode and the print is in non mm mode
	// or vice versa.
	bool 						ignore_tool_and_color_changes = (mode == CustomGCode::MultiExtruder) != (model_mode == CustomGCode::MultiExtruder);
	// If printing on a single extruder machine, make the tool changes trigger color change (M600) events.
	bool 						tool_changes_as_color_changes = mode == CustomGCode::SingleExtruder && model_mode == CustomGCode::MultiAsSingle;

	// From the last layer to the first one:
    coordf_t print_z_above = std::numeric_limits<coordf_t>::lowest();
	for (auto it_lt = m_layer_tools.rbegin(); it_lt != m_layer_tools.rend(); ++ it_lt) {
		LayerTools &lt = *it_lt;
		// Add the extruders of the current layer to the set of extruders printing at and above this print_z.
		for (unsigned int i : lt.extruders)
			extruder_printing_above[i] = true;
		// Skip all custom G-codes above this layer and skip all extruder switches.
		for (; custom_gcode_it != custom_gcode_per_print_z.gcodes.rend() && (
            (print_z_above > lt.print_z && custom_gcode_it->print_z > 0.5 * (lt.print_z + print_z_above))
            || custom_gcode_it->type == CustomGCode::ToolChange); ++ custom_gcode_it) {}
        print_z_above = lt.print_z;
		if (custom_gcode_it == custom_gcode_per_print_z.gcodes.rend())
			// Custom G-codes were processed.
			break;
		// Some custom G-code is configured for this layer or a layer below.
		const CustomGCode::Item &custom_gcode = *custom_gcode_it;
		// print_z of the layer below the current layer.
		coordf_t print_z_below = 0.;
		if (auto it_lt_below = it_lt; ++ it_lt_below != m_layer_tools.rend())
			print_z_below = it_lt_below->print_z;
        if (custom_gcode.print_z > 0.5 * (print_z_below + lt.print_z)) {
			// The custom G-code applies to the current layer.
			bool color_change = custom_gcode.type == CustomGCode::ColorChange;
			bool tool_change  = custom_gcode.type == CustomGCode::ToolChange;
			bool pause_or_custom_gcode = ! color_change && ! tool_change;
			bool apply_color_change = ! ignore_tool_and_color_changes &&
				// If it is color change, it will actually be useful as the exturder above will print.
                // BBS
				(color_change ? 
					mode == CustomGCode::SingleExtruder || 
						(custom_gcode.extruder <= int(num_filaments) && extruder_printing_above[unsigned(custom_gcode.extruder - 1)]) :
				 	tool_change && tool_changes_as_color_changes);
			if (pause_or_custom_gcode || apply_color_change)
        		lt.custom_gcode = &custom_gcode;
			// Consume that custom G-code event.
			++ custom_gcode_it;
		}
	}
}

const LayerTools& ToolOrdering::tools_for_layer(coordf_t print_z) const
{
    auto it_layer_tools = std::lower_bound(m_layer_tools.begin(), m_layer_tools.end(), LayerTools(print_z - EPSILON));
    assert(it_layer_tools != m_layer_tools.end());
    coordf_t dist_min = std::abs(it_layer_tools->print_z - print_z);
    for (++ it_layer_tools; it_layer_tools != m_layer_tools.end(); ++ it_layer_tools) {
        coordf_t d = std::abs(it_layer_tools->print_z - print_z);
        if (d >= dist_min)
            break;
        dist_min = d;
    }
    -- it_layer_tools;
    assert(dist_min < EPSILON);
    return *it_layer_tools;
}

// This function is called from Print::mark_wiping_extrusions and sets extruder this entity should be printed with (-1 .. as usual)
void WipingExtrusions::set_extruder_override(const ExtrusionEntity* entity, const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;

    auto entity_map_it = (entity_map.emplace(std::make_tuple(entity, object), ExtruderPerCopy())).first; // (add and) return iterator
    ExtruderPerCopy& copies_vector = entity_map_it->second;
    copies_vector.resize(num_of_copies, -1);

    if (copies_vector[copy_id] != -1)
        std::cout << "ERROR: Entity extruder overriden multiple times!!!\n";    // A debugging message - this must never happen.

    copies_vector[copy_id] = extruder;
}

// BBS
void WipingExtrusions::set_support_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;
    support_map.emplace(object, extruder);
}

void WipingExtrusions::set_support_interface_extruder_override(const PrintObject* object, size_t copy_id, int extruder, size_t num_of_copies)
{
    something_overridden = true;
    support_intf_map.emplace(object, extruder);
}

// Finds first non-soluble extruder on the layer
int WipingExtrusions::first_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const
{
    const LayerTools& lt = *m_layer_tools;
    for (auto extruders_it = lt.extruders.begin(); extruders_it != lt.extruders.end(); ++extruders_it)
        if (!print_config.filament_soluble.get_at(*extruders_it) && !print_config.filament_is_support.get_at(*extruders_it))
            return (*extruders_it);

    return (-1);
}

// Finds last non-soluble extruder on the layer
int WipingExtrusions::last_nonsoluble_extruder_on_layer(const PrintConfig& print_config) const
{
    const LayerTools& lt = *m_layer_tools;
    for (auto extruders_it = lt.extruders.rbegin(); extruders_it != lt.extruders.rend(); ++extruders_it)
        if (!print_config.filament_soluble.get_at(*extruders_it) && !print_config.filament_is_support.get_at(*extruders_it))
            return (*extruders_it);

    return (-1);
}

// Decides whether this entity could be overridden
bool WipingExtrusions::is_overriddable(const ExtrusionEntityCollection& eec, const PrintConfig& print_config, const PrintObject& object, const PrintRegion& region) const
{
    if (print_config.filament_soluble.get_at(m_layer_tools->extruder(eec, region)))
        return false;

    if (object.config().flush_into_objects)
        return true;

    if (!object.config().flush_into_infill || eec.role() != erInternalInfill)
        return false;

    return true;
}

// BBS
bool WipingExtrusions::is_support_overriddable(const ExtrusionRole role, const PrintObject& object) const
{
    if (!object.config().flush_into_support)
        return false;

    if (role == erMixed) {
        return object.config().support_filament == 0 || object.config().support_interface_filament == 0;
    }
    else if (role == erSupportMaterial || role == erSupportTransition) {
        return object.config().support_filament == 0;
    }
    else if (role == erSupportMaterialInterface) {
        return object.config().support_interface_filament == 0;
    }

    return false;
}

// Following function iterates through all extrusions on the layer, remembers those that could be used for wiping after toolchange
// and returns volume that is left to be wiped on the wipe tower.
float WipingExtrusions::mark_wiping_extrusions(const Print& print, unsigned int old_extruder, unsigned int new_extruder, float volume_to_wipe)
{
    const LayerTools& lt = *m_layer_tools;
    const float min_infill_volume = 0.f; // ignore infill with smaller volume than this

    // A layer that changes filament inside it prints in one pass, which has no overridden extrusions.
    if (! this->something_overridable || ! lt.in_layer_extruders.empty() || volume_to_wipe <= 0. || print.config().filament_soluble.get_at(old_extruder) || print.config().filament_soluble.get_at(new_extruder))
        return std::max(0.f, volume_to_wipe); // Soluble filament cannot be wiped in a random infill, neither the filament after it

    // BBS
    if (print.config().filament_is_support.get_at(old_extruder) || print.config().filament_is_support.get_at(new_extruder))
        return std::max(0.f, volume_to_wipe); // Support filament cannot be used to print support, infill, wipe_tower, etc.

    // we will sort objects so that dedicated for wiping are at the beginning:
    ConstPrintObjectPtrs object_list = print.objects().vector();
    // BBS: fix the exception caused by not fixed order between different objects
    std::sort(object_list.begin(), object_list.end(), [object_list](const PrintObject* a, const PrintObject* b) {
        if (a->config().flush_into_objects != b->config().flush_into_objects) {
            return a->config().flush_into_objects.getBool();
        }
        else {
            return a->id() < b->id();
        }
    });

    // We will now iterate through
    //  - first the dedicated objects to mark perimeters or infills (depending on infill_first)
    //  - second through the dedicated ones again to mark infills or perimeters (depending on infill_first)
    //  - then all the others to mark infills (in case that !infill_first, we must also check that the perimeter is finished already
    // this is controlled by the following variable:
    bool perimeters_done = false;

    for (int i=0 ; i<(int)object_list.size() + (perimeters_done ? 0 : 1); ++i) {
        if (!perimeters_done && (i==(int)object_list.size() || !object_list[i]->config().flush_into_objects)) { // we passed the last dedicated object in list
            perimeters_done = true;
            i=-1;   // let's go from the start again
            continue;
        }

        const PrintObject* object = object_list[i];

        // Finds this layer:
        const Layer* this_layer = object->get_layer_at_printz(lt.print_z, EPSILON);
        if (this_layer == nullptr)
        	continue;

        size_t num_of_copies = object->instances().size();

        // iterate through copies (aka PrintObject instances) first, so that we mark neighbouring infills to minimize travel moves
        for (unsigned int copy = 0; copy < num_of_copies; ++copy) {
            for (const LayerRegion *layerm : this_layer->regions()) {
                const auto &region = layerm->region();

                if (!object->config().flush_into_infill && !object->config().flush_into_objects && !object->config().flush_into_support)
                    continue;
                bool wipe_into_infill_only = !object->config().flush_into_objects && object->config().flush_into_infill;
                bool is_infill_first = region.config().is_infill_first;
                if (is_infill_first != perimeters_done || wipe_into_infill_only) {
                    for (const ExtrusionEntity* ee : layerm->fills.entities) {                      // iterate through all infill Collections
                        auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);

                        if (!is_overriddable(*fill, print.config(), *object, region))
                            continue;

                        if (wipe_into_infill_only && ! is_infill_first)
                            // In this case we must check that the original extruder is used on this layer before the one we are overridding
                            // (and the perimeters will be finished before the infill is printed):
                            if (!lt.is_extruder_order(lt.wall_extruder_id(region), new_extruder))
                                continue;

                        if ((!is_entity_overridden(fill, object, copy) && fill->total_volume() > min_infill_volume))
                        {     // this infill will be used to wipe this extruder
                            set_extruder_override(fill, object, copy, new_extruder, num_of_copies);
                            if ((volume_to_wipe -= float(fill->total_volume())) <= 0.f)
                            	// More material was purged already than asked for.
	                            return 0.f;
                        }
                    }
                }

                // Now the same for perimeters - see comments above for explanation:
                if (object->config().flush_into_objects && is_infill_first == perimeters_done)
                {
                    for (const ExtrusionEntity* ee : layerm->perimeters.entities) {
                        auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                        if (is_overriddable(*fill, print.config(), *object, region) && !is_entity_overridden(fill, object, copy) && fill->total_volume() > min_infill_volume) {
                            set_extruder_override(fill, object, copy, new_extruder, num_of_copies);
                            if ((volume_to_wipe -= float(fill->total_volume())) <= 0.f)
                            	// More material was purged already than asked for.
	                            return 0.f;
                        }
                    }
                }
            }

            // BBS
            if (object->config().flush_into_support) {
                auto& object_config = object->config();
                const SupportLayer* this_support_layer = object->get_support_layer_at_printz(lt.print_z, EPSILON);

                do {
                    if (this_support_layer == nullptr)
                        break;

                    bool support_overriddable = object_config.support_filament == 0;
                    bool support_intf_overriddable = object_config.support_interface_filament == 0;
                    if (!support_overriddable && !support_intf_overriddable)
                        break;

                    auto &entities = this_support_layer->support_fills.entities;
                    if (support_overriddable && !is_support_overridden(object) && !(object_config.support_interface_not_for_body.value && !support_intf_overriddable &&(new_extruder==object_config.support_interface_filament-1||old_extruder==object_config.support_interface_filament-1))) {
                        set_support_extruder_override(object, copy, new_extruder, num_of_copies);
                        for (const ExtrusionEntity* ee : entities) {
                            if (ee->role() == erSupportMaterial || ee->role() == erSupportTransition)
                                volume_to_wipe -= ee->total_volume();

                            if (volume_to_wipe <= 0.f)
                                return 0.f;
                        }
                    }

                    if (support_intf_overriddable && !is_support_interface_overridden(object)) {
                        set_support_interface_extruder_override(object, copy, new_extruder, num_of_copies);
                        for (const ExtrusionEntity* ee : entities) {
                            if (ee->role() == erSupportMaterialInterface)
                                volume_to_wipe -= ee->total_volume();

                            if (volume_to_wipe <= 0.f)
                                return 0.f;
                        }
                    }
                } while (0);
            }
        }
    }
	// Some purge remains to be done on the Wipe Tower.
    assert(volume_to_wipe > 0.);
    return volume_to_wipe;
}



// Called after all toolchanges on a layer were mark_infill_overridden. There might still be overridable entities,
// that were not actually overridden. If they are part of a dedicated object, printing them with the extruder
// they were initially assigned to might mean violating the perimeter-infill order. We will therefore go through
// them again and make sure we override it.
void WipingExtrusions::ensure_perimeters_infills_order(const Print& print)
{
    const LayerTools& lt = *m_layer_tools;
	if (! this->something_overridable || ! lt.in_layer_extruders.empty())
		return;

    unsigned int first_nonsoluble_extruder = first_nonsoluble_extruder_on_layer(print.config());
    unsigned int last_nonsoluble_extruder = last_nonsoluble_extruder_on_layer(print.config());

    for (const PrintObject* object : print.objects()) {
        // Finds this layer:
        const Layer* this_layer = object->get_layer_at_printz(lt.print_z, EPSILON);
        if (this_layer == nullptr)
        	continue;
        size_t num_of_copies = object->instances().size();

        for (size_t copy = 0; copy < num_of_copies; ++copy) {    // iterate through copies first, so that we mark neighbouring infills to minimize travel moves
            for (const LayerRegion *layerm : this_layer->regions()) {
                const auto &region = layerm->region();
                //BBS
                if (!object->config().flush_into_infill && !object->config().flush_into_objects)
                    continue;

                bool is_infill_first = region.config().is_infill_first;
                for (const ExtrusionEntity* ee : layerm->fills.entities) {                      // iterate through all infill Collections
                    auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);

                    if (!is_overriddable(*fill, print.config(), *object, region)
                     || is_entity_overridden(fill, object, copy) )
                        continue;

                    // This infill could have been overridden but was not - unless we do something, it could be
                    // printed before its perimeter, or not be printed at all (in case its original extruder has
                    // not been added to LayerTools
                    // Either way, we will now force-override it with something suitable:
                    //BBS
                    if (is_infill_first
                    //BBS
                    //|| object->config().flush_into_objects  // in this case the perimeter is overridden, so we can override by the last one safely
                    || lt.is_extruder_order(lt.wall_extruder_id(region), last_nonsoluble_extruder    // !infill_first, but perimeter is already printed when last extruder prints
                    || ! lt.has_extruder(lt.sparse_infill_filament_id(region)))) // we have to force override - this could violate infill_first (FIXME)
                        set_extruder_override(fill, object, copy, (is_infill_first ? first_nonsoluble_extruder : last_nonsoluble_extruder), num_of_copies);
                    else {
                        // In this case we can (and should) leave it to be printed normally.
                        // Force overriding would mean it gets printed before its perimeter.
                    }
                }

                // Now the same for perimeters - see comments above for explanation:
                for (const ExtrusionEntity* ee : layerm->perimeters.entities) {                      // iterate through all perimeter Collections
                    auto* fill = dynamic_cast<const ExtrusionEntityCollection*>(ee);
                    if (is_overriddable(*fill, print.config(), *object, region) && ! is_entity_overridden(fill, object, copy))
                        set_extruder_override(fill, object, copy, (is_infill_first ? last_nonsoluble_extruder : first_nonsoluble_extruder), num_of_copies);
                }
            }
        }
    }
}

// Following function is called from GCode::process_layer and returns pointer to vector with information about which extruders should be used for given copy of this entity.
// If this extrusion does not have any override, nullptr is returned.
// Otherwise it modifies the vector in place and changes all -1 to correct_extruder_id (at the time the overrides were created, correct extruders were not known,
// so -1 was used as "print as usual").
// The resulting vector therefore keeps track of which extrusions are the ones that were overridden and which were not. If the extruder used is overridden,
// its number is saved as is (zero-based index). Regular extrusions are saved as -number-1 (unfortunately there is no negative zero).
const WipingExtrusions::ExtruderPerCopy* WipingExtrusions::get_extruder_overrides(const ExtrusionEntity* entity, const PrintObject* object, int correct_extruder_id, size_t num_of_copies)
{
	ExtruderPerCopy *overrides = nullptr;
    auto entity_map_it = entity_map.find(std::make_tuple(entity, object));
    if (entity_map_it != entity_map.end()) {
        overrides = &entity_map_it->second;
    	overrides->resize(num_of_copies, -1);
	    // Each -1 now means "print as usual" - we will replace it with actual extruder id (shifted it so we don't lose that information):
	    std::replace(overrides->begin(), overrides->end(), -1, -correct_extruder_id-1);
	}
    return overrides;
}

// BBS
int WipingExtrusions::get_support_extruder_overrides(const PrintObject* object)
{
    auto iter = support_map.find(object);
    if (iter != support_map.end())
        return iter->second;

    return -1;
}

int WipingExtrusions::get_support_interface_extruder_overrides(const PrintObject* object)
{
    auto iter = support_intf_map.find(object);
    if (iter != support_intf_map.end())
        return iter->second;

    return -1;
}

bool ToolOrdering::is_last_extrusion_layer(coordf_t print_z, unsigned int extruder_id) const
{
    auto it = m_last_layer_per_extruder.find(extruder_id);
    if (it == m_last_layer_per_extruder.end())
        return true;
    return print_z >= it->second - EPSILON;
}
} // namespace Slic3r
