#include "PurgeTower.hpp"

#include "../AdaptiveLayerMerge.hpp"
#include "../Config.hpp"
#include "../Geometry.hpp"
#include "../MultiNozzleUtils.hpp"
#include "../Point.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Slicing.hpp"
#include "../libslic3r.h"
#include "ToolOrdering.hpp"
#include "WipeTower.hpp"
#include "WipeTower2.hpp"

#include <Eigen/Geometry>

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <set>
#include <vector>

namespace Slic3r {

namespace {

class Type1PurgeTower : public PurgeTower
{
public:
    void build(Print &print, WipeTowerData &data, FakeWipeTower &fake, bool foundation_required) const override;
    bool primes_every_extruder() const override { return false; }
    bool primes_at_print_start(const PrintConfig & /*config*/) const override { return false; }
    bool has_final_purge() const override { return false; }
    bool offsets_ribs_before_rotating() const override { return false; }
    bool supports_cone_wall() const override { return false; }
};

class Type2PurgeTower : public PurgeTower
{
public:
    void build(Print &print, WipeTowerData &data, FakeWipeTower &fake, bool foundation_required) const override;
    bool primes_every_extruder() const override { return true; }
    bool primes_at_print_start(const PrintConfig &config) const override { return config.single_extruder_multi_material_priming; }
    bool has_final_purge() const override { return true; }
    bool offsets_ribs_before_rotating() const override { return true; }
    bool supports_cone_wall() const override { return true; }

private:
    // Whether each tool change purges the flush volume of the filament pair rather than the prime volume.
    static bool purges_flush_volumes(const PrintConfig &config)
    {
        return config.purge_in_prime_tower && config.single_extruder_multi_material;
    }
};

// Multi-diameter mode: a grid layer no nozzle prints on has no filament in the tool ordering and is no layer
// change. The tower may still print there (its foundation, or a slab that ends between two object layers), so
// such a layer gets the filament of the tower extrusions. A layer the planner folded into the slab above has an
// empty result, and a compacted tower skips a sparse layer: both stay without a filament.
static void seed_emitted_tower_layers(WipeTowerData &data, bool sparse_layers_skipped)
{
    std::vector<int> filaments;
    filaments.reserve(data.tool_changes.size());
    for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes)
        filaments.push_back(layer.empty() || (sparse_layers_skipped && wipe_tower_layer_is_sparse(layer)) ? -1 : layer.front().new_tool);
    data.tool_ordering.seed_tower_layers(filaments);
}

void Type1PurgeTower::build(Print &print, WipeTowerData &data, FakeWipeTower &fake, bool foundation_required) const
{
    const PrintConfig &config = print.config();
    const unsigned int number_of_extruders = (unsigned int) (config.filament_colour.values.size());

    // in BBL machine, wipe tower is only use to prime extruder. So just use a global wipe volume.
    WipeTower wipe_tower(config, print.get_plate_index(), print.get_plate_origin(), data.tool_ordering.first_extruder(),
                         data.tool_ordering.empty() ? 0.f : data.tool_ordering.back().print_z, data.tool_ordering.all_extruders(),
                         print.is_BBL_printer());
    // Orca: the tower's first-layer flow follows the user's first-layer flow ratio (BBS reads
    // its initial_layer_flow_ratio here — STUDIO-14254; first_layer_flow_ratio is Orca's analog,
    // default 1.0 in both). Honor the set_other_flow_ratios gate that governs the option
    // everywhere else.
    wipe_tower.set_first_layer_flow_ratio(print.default_object_config().set_other_flow_ratios
                                              ? float(print.default_region_config().first_layer_flow_ratio)
                                              : 1.f);
    wipe_tower.set_has_tpu_filament(print.has_tpu_filament());
    // The tower's first layer needs a foundation only when something else prints on the first layer.
    wipe_tower.set_foundation_required(foundation_required);
    const bool rack = print.uses_rack_prime_tower();
    wipe_tower.set_multi_diameter_print(print.uses_multiple_nozzle_diameters());
    wipe_tower.set_tower_grid_reference_nozzle(float(layer_grid_nozzle_diameter(print.full_print_config())));
    wipe_tower.set_tower_grid_layer_height(float(print.objects().front()->slicing_parameters().layer_height));
    wipe_tower.set_per_nozzle_tower_params(multi_nozzle_diameter_mode_enabled(print.full_print_config()));
    // Per-layer filament->nozzle grouping. sort_and_build_data() above publishes it on the Print
    // for by-layer prints; by-object prints publish only later (psSkirtBrim), so fall back to the
    // ToolOrdering's own copy there. set_extruder() below dereferences it, so it must be set first.
    auto print_group_result = print.get_layered_nozzle_group_result();
    const MultiNozzleUtils::LayeredNozzleGroupResult &nozzle_group_result =
        print_group_result ? *print_group_result : data.tool_ordering.get_layered_nozzle_group_result();
    wipe_tower.set_nozzle_group_result(nozzle_group_result);
    {
        // Orca: acceleration options are object-scope (PrintConfig members in BBS), so resolve
        // the per-variant columns here; initial_layer_travel_acceleration is FloatOrPercent
        // over travel_acceleration and needs the full config to resolve.
        std::vector<double> first_layer_travel_accels;
        for (size_t i = 0; i < config.initial_layer_travel_acceleration.values.size(); ++i)
            first_layer_travel_accels.emplace_back(print.full_print_config().get_abs_value_at("initial_layer_travel_acceleration", i));
        wipe_tower.set_accelerations(print.default_object_config().default_acceleration.values,
                                     print.default_object_config().initial_layer_acceleration.values,
                                     print.default_object_config().travel_acceleration.values,
                                     first_layer_travel_accels);
    }
    // Feed the has_filament_switcher device flag (develop-only dynamic key, read defensively from
    // the full config — no shipping profile sets it) and the shared printable bed used by the PETG
    // pre-extrusion offset clamp. Both are inert unless has_filament_switcher is set.
    {
        const ConfigOptionBool* hfs = print.full_print_config().option<ConfigOptionBool>("has_filament_switcher");
        wipe_tower.set_has_filament_switcher(hfs && hfs->value);
    }
    wipe_tower.set_shared_print_bed(print.get_extruder_shared_printable_polygon());
    // Set the extruder & material properties at the wipe tower object.
    for (size_t i = 0; i < number_of_extruders; ++i)
        wipe_tower.set_extruder(i, config, rack ? size_t(print.get_filament_config_indx(int(i), 0)) : i);
    if (rack && print.single_diameter_layering_nozzle() > EPSILON)
        wipe_tower.set_single_diameter_parameters(float(print.single_diameter_layering_nozzle()));

    // BBS: remove priming logic
    // data.priming = Slic3r::make_unique<std::vector<WipeTower::ToolChangeResult>>(
    //    wipe_tower.prime((float)print.skirt_first_layer_height(), data.tool_ordering.all_extruders(), false));

    std::set<int> used_filament_ids;

    // Lets go through the wipe tower layers and determine pairs of extruder changes for each
    // to pass to wipe_tower (so that it can use it for planning the layout of the tower)
    {
    // Get wiping matrix to get number of extruders and convert vector<double> to vector<float>:
    bool               is_mutli_extruder = config.nozzle_diameter.values.size() > 1;
    size_t nozzle_nums = config.nozzle_diameter.values.size();
    using FlushMatrix = std::vector<std::vector<float>>;
    std::vector<FlushMatrix> multi_extruder_flush;
    for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(config.flush_volumes_matrix.values, nozzle_id, nozzle_nums)));
        std::vector<std::vector<float>> wipe_volumes;
        for (unsigned int i = 0; i < number_of_extruders; ++i)
            wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));

        multi_extruder_flush.emplace_back(wipe_volumes);
    }

    // Per-carousel-slot purge tracking via NozzleStatusRecorder (BBS pattern); the layered
    // group result set on the tower above resolves each filament to its nozzle slot per layer.
    MultiNozzleUtils::NozzleStatusRecorder nozzle_recorder;

    std::vector<int>filament_maps = print.get_filament_maps();
    int layer_idx = -1;

    unsigned int current_filament_id = data.tool_ordering.first_extruder();
    // Initialize NozzleStatusRecorder with the first filament's carousel slot
    {
        auto nozzle = nozzle_group_result.get_nozzle_for_filament(current_filament_id, layer_idx);
        if (nozzle)
            nozzle_recorder.set_nozzle_status(nozzle->group_id, current_filament_id, nozzle->extruder_id);
    }

    for (auto& layer_tools : data.tool_ordering.layer_tools()) { // for all layers
        ++layer_idx;

        if (!layer_tools.has_wipe_tower) {
            if (!rack)
                continue;
            // This layer changes tools directly because it has no wipe-tower visit. Keep the planner's
            // loaded-filament and nozzle state aligned with the G-code writer before the next tower layer.
            for (const unsigned int filament_id : layer_tools.extruders) {
                auto nozzle_info = nozzle_group_result.get_nozzle_for_filament(filament_id, layer_idx);
                if (!nozzle_info)
                    continue;
                current_filament_id = filament_id;
                nozzle_recorder.set_nozzle_status(nozzle_info->group_id, filament_id, nozzle_info->extruder_id);
            }
            continue;
        }
        const float tower_z = float(rack ? layer_tools.print_z : layer_tools.wipe_tower_print_z);
        bool first_layer = &layer_tools == &data.tool_ordering.front();
        wipe_tower.plan_toolchange(tower_z, (float)layer_tools.wipe_tower_layer_height, current_filament_id, current_filament_id);

        used_filament_ids.insert(layer_tools.extruders.begin(), layer_tools.extruders.end());

        for (const auto filament_id : layer_tools.extruders) {
            if (filament_id == current_filament_id)
                continue;

            float volume_to_purge = 0;

            // Per-carousel-slot purge tracking via NozzleStatusRecorder
            {
                auto nozzle_info = nozzle_group_result.get_nozzle_for_filament(filament_id, layer_idx);
                if (nozzle_info) {
                    int extruder_id = nozzle_info->extruder_id;
                    int nozzle_id   = nozzle_info->group_id;
                    int prev_nozzle_filament = nozzle_recorder.get_filament_in_nozzle(nozzle_id);

                    if (!nozzle_recorder.is_nozzle_empty(nozzle_id) &&
                        static_cast<int>(filament_id) != prev_nozzle_filament) {
                        volume_to_purge = multi_extruder_flush[extruder_id][prev_nozzle_filament][filament_id];
                        // Fast purge mode uses flush_multiplier_fast; Default is inert.
                        float flush_multiplier = (config.prime_volume_mode == PrimeVolumeMode::pvmFast)
                            ? config.flush_multiplier_fast.get_at(extruder_id)
                            : config.flush_multiplier.get_at(extruder_id);
                        volume_to_purge *= flush_multiplier;
                        volume_to_purge = layer_tools.wiping_extrusions().mark_wiping_extrusions(
                            print, current_filament_id, filament_id, volume_to_purge);
                    }
                    nozzle_recorder.set_nozzle_status(nozzle_id, filament_id, extruder_id);
                }
            }

            //During the filament change, the extruder will extrude an extra length of grab_length for the corresponding detection, so the purge can reduce this length.
            int grab_extruder_id = filament_maps[filament_id] - 1;
            float grab_purge_volume = config.grab_length.get_at(grab_extruder_id) * 2.4; //(diameter/2)^2*PI=2.4
            volume_to_purge = std::max(0.f, volume_to_purge - grab_purge_volume);

            // Prime volume per-filament: the tower now picks extruder-change vs nozzle-change
            // (carousel) internally per plan layer, so pass both candidates (BBS pattern).
            float wipe_volume_ec = filament_id < config.filament_prime_volume.values.size()
                ? config.filament_prime_volume.values[filament_id]
                : (float) config.prime_volume;
            float wipe_volume_nc = filament_id < config.filament_prime_volume_nc.values.size()
                ? config.filament_prime_volume_nc.values[filament_id]
                : (float) config.prime_volume;
            if (config.prime_volume_mode == PrimeVolumeMode::pvmSaving) {
                wipe_volume_ec = 15.f;
                wipe_volume_nc = 15.f;
            }

            wipe_tower.plan_toolchange(tower_z, (float)layer_tools.wipe_tower_layer_height, current_filament_id, filament_id,
                wipe_volume_ec, wipe_volume_nc, volume_to_purge);
            current_filament_id = filament_id;
        }
        layer_tools.wiping_extrusions().ensure_perimeters_infills_order(print);

        // if enable timelapse, slice all layer
        if (config.enable_wrapping_detection || print.enable_timelapse_print()) {
            if (layer_tools.wipe_tower_partitions == 0) wipe_tower.set_last_layer_extruder_fill(false);
            continue;
        }

        if (&layer_tools == &data.tool_ordering.back() || (&layer_tools + 1)->wipe_tower_partitions == 0)
            break;
    }
    }

    wipe_tower.set_used_filament_ids(std::vector<int>(used_filament_ids.begin(), used_filament_ids.end()));
    if (!rack && has_extruder_layer_heights(config))
        wipe_tower.set_tool_layer_heights(LayerHeightTools(print), print.default_object_config().layer_height.value, data.tool_ordering.all_extruders());

    std::vector<int> categories;
    for (size_t i = 0; i < config.filament_adhesiveness_category.values.size(); ++i) {
        categories.push_back(config.filament_adhesiveness_category.get_at(i));
    }
    wipe_tower.set_filament_categories(categories);

    // Generate the wipe tower layers.
    data.tool_changes.reserve(data.tool_ordering.layer_tools().size());
    wipe_tower.generate_new(data.tool_changes);
    if (rack) {
        seed_emitted_tower_layers(data, wipe_tower_sparse_layers_skipped(config));
        auto &changes = data.tool_changes;
        if (std::all_of(changes.begin(), changes.end(), [](const auto &layer) { return layer.empty(); }))
            changes.clear();
    }
    data.depth      = wipe_tower.get_depth();
    data.width      = wipe_tower.width();
    data.brim_width = wipe_tower.get_brim_width();
    data.bbx = wipe_tower.get_bbx();
    data.rib_offset = wipe_tower.get_rib_offset();

    // Unload the current filament over the purge tower.
    const coordf_t layer_height = rack && print.single_diameter_layering_nozzle() > EPSILON ?
        print.objects().front()->slicing_parameters().layer_height : print.objects().front()->config().layer_height.value;
    bool generate_final_purge = true;
    if (data.tool_ordering.back().wipe_tower_partitions > 0) {
        // The wipe tower goes up to the last layer of the print.
        if (wipe_tower.layer_finished()) {
            // The wipe tower is printed to the top of the print and it has no space left for the final extruder purge.
            // Lift Z to the next layer.
            wipe_tower.set_layer(float(data.tool_ordering.back().print_z + layer_height), float(layer_height), 0, false,
                                 true);
        } else {
            // There is yet enough space at this layer of the wipe tower for the final purge.
        }
    } else {
        // The wipe tower does not reach the last print layer.
        // Skip final purge to avoid generating purge lines in mid-air.
        assert(data.tool_ordering.back().wipe_tower_partitions == 0);
        generate_final_purge = false;
    }
    data.final_purge = generate_final_purge
        ? Slic3r::make_unique<WipeTower::ToolChangeResult>(wipe_tower.tool_change((unsigned int)(-1)))
        : Slic3r::make_unique<WipeTower::ToolChangeResult>();

    data.used_filament         = wipe_tower.get_used_filament();
    data.number_of_toolchanges = wipe_tower.get_number_of_toolchanges();
    data.construct_mesh(wipe_tower.width(), wipe_tower.get_depth(), wipe_tower.get_height(), wipe_tower.get_brim_width(), config.wipe_tower_wall_type.value == WipeTowerWallType::wtwRib,
                                     wipe_tower.get_rib_width(), wipe_tower.get_rib_length(), config.wipe_tower_fillet_wall.value);
    const Vec3d origin                      = print.get_plate_origin();
    fake.rib_offset = wipe_tower.get_rib_offset();
    fake.set_fake_extrusion_data(wipe_tower.position() + fake.rib_offset, wipe_tower.width(), wipe_tower.get_height(), wipe_tower.get_layer_height(),
                                              data.depth,
                                              data.brim_width, {scale_(origin.x()), scale_(origin.y())});
    fake.outer_wall = wipe_tower.get_outer_wall();
}

void Type2PurgeTower::build(Print &print, WipeTowerData &data, FakeWipeTower &fake, bool /*foundation_required*/) const
{
    const PrintConfig &config = print.config();
    const unsigned int number_of_extruders = (unsigned int) (config.filament_colour.values.size());

    // Get wiping matrix to get number of extruders and convert vector<double> to vector<float>:
    std::vector<float> flush_matrix(cast<float>(config.flush_volumes_matrix.values));
    // Extract purging volumes for each extruder pair:
    std::vector<std::vector<float>> wipe_volumes;
    for (unsigned int i = 0; i<number_of_extruders; ++i)
        wipe_volumes.push_back(std::vector<float>(flush_matrix.begin()+i*number_of_extruders, flush_matrix.begin()+(i+1)*number_of_extruders));

    // Orca: itertate over wipe_volumes and change the non-zero values to the prime_volume
    if (!purges_flush_volumes(config)) {
        for (unsigned int i = 0; i < number_of_extruders; ++i) {
            for (unsigned int j = 0; j < number_of_extruders; ++j) {
                if (wipe_volumes[i][j] > 0) {
                    wipe_volumes[i][j] = config.prime_volume;
                }
            }
        }
    }
    // Initialize the wipe tower.
    WipeTower2 wipe_tower(config, print.default_region_config(), print.get_plate_index(), print.get_plate_origin(), wipe_volumes,
                          data.tool_ordering.first_extruder(), print.is_BBL_printer());

    // wipe_tower.set_retract();
    // wipe_tower.set_zhop();

    // Set the extruder & material properties at the wipe tower object.
    for (size_t i = 0; i < number_of_extruders; ++i)
        wipe_tower.set_extruder(i, config, print.default_object_config().layer_height.value);

    data.priming = Slic3r::make_unique<std::vector<WipeTower::ToolChangeResult>>(
        wipe_tower.prime((float)print.skirt_first_layer_height(), data.tool_ordering.all_extruders(), false));

    // Lets go through the wipe tower layers and determine pairs of extruder changes for each
    // to pass to wipe_tower (so that it can use it for planning the layout of the tower)
    {
        unsigned int current_extruder_id = data.tool_ordering.all_extruders().back();
        for (auto &layer_tools : data.tool_ordering.layer_tools()) { // for all layers
            if (!layer_tools.has_wipe_tower)
                continue;
            bool first_layer = &layer_tools == &data.tool_ordering.front();
            wipe_tower.plan_toolchange((float) layer_tools.wipe_tower_print_z, (float) layer_tools.wipe_tower_layer_height, current_extruder_id,
                                       current_extruder_id, false);
            for (const auto extruder_id : layer_tools.extruders) {
                if ((first_layer && extruder_id == data.tool_ordering.all_extruders().back()) || extruder_id !=
                    current_extruder_id) {
                    const bool foundation = std::find(layer_tools.foundation_tools.begin(), layer_tools.foundation_tools.end(),
                                                      extruder_id) != layer_tools.foundation_tools.end();
                    float volume_to_wipe = foundation ? 0.f : config.prime_volume.value;
                    if (purges_flush_volumes(config)) {
                        volume_to_wipe = wipe_volumes[current_extruder_id][extruder_id]; // total volume to wipe after this toolchange
                        volume_to_wipe *= config.flush_multiplier.get_at(0);
                        // Not all of that can be used for infill purging:
                        volume_to_wipe -= (float) config.filament_minimal_purge_on_wipe_tower.get_at(extruder_id);

                        // try to assign some infills/objects for the wiping:
                        volume_to_wipe = layer_tools.wiping_extrusions().mark_wiping_extrusions(print, current_extruder_id, extruder_id,
                                                                                                volume_to_wipe);

                        // add back the minimal amount toforce on the wipe tower:
                        volume_to_wipe += (float) config.filament_minimal_purge_on_wipe_tower.get_at(extruder_id);
                    }

                    // request a toolchange at the wipe tower with at least volume_to_wipe purging amount
                    wipe_tower.plan_toolchange((float) layer_tools.wipe_tower_print_z, (float) layer_tools.wipe_tower_layer_height,
                                               current_extruder_id, extruder_id, volume_to_wipe);
                    current_extruder_id = extruder_id;
                }
            }
            layer_tools.wiping_extrusions().ensure_perimeters_infills_order(print);
            if (&layer_tools == &data.tool_ordering.back() || (&layer_tools + 1)->wipe_tower_partitions == 0)
                break;
        }
    }

    // Generate the wipe tower layers.
    data.tool_changes.reserve(data.tool_ordering.layer_tools().size());
    wipe_tower.generate(data.tool_changes);
    data.depth             = wipe_tower.get_depth();
    data.width             = wipe_tower.width();
    data.z_and_depth_pairs = wipe_tower.get_z_and_depth_pairs();
    data.brim_width        = wipe_tower.get_brim_width();
    data.height            = wipe_tower.get_wipe_tower_height();
    data.bbx               = wipe_tower.get_bbx();
    data.rib_offset        = wipe_tower.get_rib_offset();

    // Unload the current filament over the purge tower.
    coordf_t layer_height = print.objects().front()->config().layer_height.value;
    const bool independent_columns = wipe_tower.has_independent_tool_layers();
    bool generate_final_purge = true;
    if (!independent_columns && data.tool_ordering.back().wipe_tower_partitions > 0) {
        // The wipe tower goes up to the last layer of the print.
        if (wipe_tower.layer_finished()) {
            // The wipe tower is printed to the top of the print and it has no space left for the final extruder purge.
            // Lift Z to the next layer.
            wipe_tower.set_layer(float(data.tool_ordering.back().print_z + layer_height), float(layer_height), 0, false,
                                 true);
        } else {
            // There is yet enough space at this layer of the wipe tower for the final purge.
        }
    } else if (!independent_columns && config.single_extruder_multi_material) {
        // The tower stops below the last print layer, but a single-extruder MMU still has to unload the last
        // filament. Unload at the object's top layer so the nozzle doesn't descend into the part on its way
        // to the tower.
        wipe_tower.set_layer(float(data.tool_ordering.back().print_z), float(layer_height), 0, false, true);
    } else {
        // The wipe tower does not reach the last print layer and nothing needs unloading: without SEMM the
        // final purge only rams, with no retraction or parking, so it would just extrude in mid-air.
        // Skip final purge to avoid generating purge lines in mid-air.
        generate_final_purge = false;
    }
    data.final_purge = generate_final_purge
        ? Slic3r::make_unique<WipeTower::ToolChangeResult>(wipe_tower.tool_change((unsigned int)(-1)))
        : Slic3r::make_unique<WipeTower::ToolChangeResult>();

    data.used_filament         = wipe_tower.get_used_filament();
    data.number_of_toolchanges = wipe_tower.get_number_of_toolchanges();
    // Only a cone wall prints the stabilization cone, whatever cone angle the config holds.
    const float cone_angle = config.wipe_tower_wall_type.value == WipeTowerWallType::wtwCone ?
                                 static_cast<float>(config.wipe_tower_cone_angle.value) : 0.f;
    data.construct_mesh(wipe_tower.width(), wipe_tower.get_depth(),
                                     wipe_tower.get_wipe_tower_height(), wipe_tower.get_brim_width(),
                                     config.wipe_tower_wall_type.value == WipeTowerWallType::wtwRib,
                                     wipe_tower.get_rib_width(), wipe_tower.get_rib_length(),
                                     config.wipe_tower_fillet_wall.value, cone_angle);
    const Vec3d origin                      = print.get_plate_origin();
    // FakeWipeTower::pos is a bed-frame translation applied after rotation
    // (getFakeExtrusionPathsFromWipeTower2 rotates about the local origin), so the
    // tower-local rib offset must be rotated into the bed frame first.
    fake.rib_offset = Eigen::Rotation2Df(Geometry::deg2rad((float)config.wipe_tower_rotation_angle.value)) *
                                   wipe_tower.get_rib_offset();
    fake.set_fake_extrusion_data(wipe_tower.position() + fake.rib_offset, wipe_tower.width(), wipe_tower.get_wipe_tower_height(),
                                              config.initial_layer_print_height, data.depth,
                                              data.z_and_depth_pairs, data.brim_width,
                                              config.wipe_tower_rotation_angle, cone_angle,
                                              {scale_(origin.x()), scale_(origin.y())});
}

} // namespace

const PurgeTower &purge_tower(WipeTowerType type)
{
    static const Type1PurgeTower type1;
    static const Type2PurgeTower type2;
    return type == WipeTowerType::Type2 ? static_cast<const PurgeTower &>(type2) : type1;
}

} // namespace Slic3r
