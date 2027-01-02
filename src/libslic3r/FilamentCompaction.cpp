#include "FilamentCompaction.hpp"

#include "Config.hpp"
#include "CustomGCode.hpp"
#include "Exception.hpp"
#include "FilamentMixer.hpp"
#include "I18N.hpp"
#include "Model.hpp"
#include "Preset.hpp"
#include "Print.hpp" // ModelFilaments
#include "PrintConfig.hpp"
#include "TriangleSelector.hpp"

#include <algorithm>
#include <boost/format.hpp>
#include <cstddef>
#include <cassert>
#include <memory>
#include <vector>
#include <string>
#include <utility>

namespace Slic3r {

// 1-based filament references in a region/object config; 0 means inherit.
static const char* s_filament_keys[] = {
    "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
    "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id",
    "support_filament", "support_interface_filament",
};

int FilamentCompaction::tool_of_slot(int slot_0based) const
{
    if (slot_of_tool.empty())
        return slot_0based;
    auto it = std::find(slot_of_tool.begin(), slot_of_tool.end(), slot_0based);
    return it == slot_of_tool.end() ? -1 : int(it - slot_of_tool.begin());
}

bool FilamentCompaction::plans_extruders() const
{
    return std::any_of(extruder_of_tool.begin(), extruder_of_tool.end(), [](int extruder) { return extruder >= 0; });
}

int FilamentCompaction::extruder_of_slot(int slot_0based) const
{
    const int tool = tool_of_slot(slot_0based);
    if (tool < 0 || extruder_of_tool.empty())
        return tool;
    return size_t(tool) < extruder_of_tool.size() ? extruder_of_tool[size_t(tool)] : -1;
}

int FilamentCompaction::project_slot_of_tool(int tool) const
{
    if (tool < 0 || size_t(tool) >= slot_of_tool.size())
        return tool;
    if (slot_of_tool[tool] >= 0)
        return slot_of_tool[tool];
    // A filler tool: its column is a copy of the first used slot's.
    for (int slot : slot_of_tool)
        if (slot >= 0)
            return slot;
    return tool;
}

std::vector<int> FilamentCompaction::project_filament_map(size_t filament_count, size_t extruder_count) const
{
    std::vector<int> map(filament_count, 1);
    for (size_t slot = 0; slot < filament_count; ++slot) {
        const int extruder = extruder_of_slot(int(slot));
        if (extruder >= 0 && size_t(extruder) < extruder_count)
            map[slot] = extruder + 1;
    }
    return map;
}

DuplicateToolAssignment::DuplicateToolAssignment(int tool, int slot_a, int slot_b)
    : SlicingError((boost::format(L("Filaments %1% and %2% both print from tool %3%, which holds one filament. Load them in different tools and sync filaments, or print them on separate plates."))
                    % (slot_a + 1) % (slot_b + 1) % (tool + 1)).str())
    , tool(tool), slot_a(slot_a), slot_b(slot_b)
{}

std::vector<int> resolve_filament_tools(const std::vector<int>& order, const std::vector<int>& pinned, const std::vector<int>& demoted,
                                        size_t tool_count, size_t filament_count)
{
    const auto is_demoted = [&demoted](int slot) { return std::find(demoted.begin(), demoted.end(), slot) != demoted.end(); };
    std::vector<int> slot_of_tool(tool_count, -1);
    std::vector<int> pending;
    for (int slot : order) {
        const int tool = size_t(slot) < pinned.size() && !is_demoted(slot) ? pinned[slot] : -1;
        if (tool < 0 || size_t(tool) >= tool_count) {
            pending.push_back(slot);
            continue;
        }
        if (slot_of_tool[tool] >= 0)
            throw DuplicateToolAssignment(tool, slot_of_tool[tool], slot);
        slot_of_tool[tool] = slot;
    }
    std::stable_partition(pending.begin(), pending.end(), [&](int slot) { return !is_demoted(slot); });
    // The slots that fit beside the pinned ones are the surest; only they may keep their own tool,
    // so a less sure slot never pushes a surer one past the tools.
    const size_t taken_tools = size_t(std::count_if(slot_of_tool.begin(), slot_of_tool.end(), [](int slot) { return slot >= 0; }));
    size_t       fitting     = std::min(pending.size(), tool_count - taken_tools);
    for (size_t i = 0; i < fitting;) {
        const int slot = pending[i];
        if (!is_demoted(slot) && size_t(slot) < tool_count && slot_of_tool[slot] < 0) {
            slot_of_tool[slot] = slot;
            pending.erase(pending.begin() + i);
            --fitting;
        } else
            ++i;
    }
    // The rest take the lowest free tool, surest first; the ones that find none go past the tools.
    std::vector<int> overflow;
    for (int slot : pending) {
        auto free_tool = std::find(slot_of_tool.begin(), slot_of_tool.end(), -1);
        if (free_tool == slot_of_tool.end())
            overflow.push_back(slot);
        else
            *free_tool = slot;
    }
    while (!slot_of_tool.empty() && slot_of_tool.back() < 0)
        slot_of_tool.pop_back();
    // Holes hold unused project slots so every tool has a config column.
    std::vector<bool> taken(filament_count, false);
    for (int slot : slot_of_tool)
        if (slot >= 0 && size_t(slot) < filament_count)
            taken[slot] = true;
    for (size_t tool = 0; tool < slot_of_tool.size(); ++tool) {
        if (slot_of_tool[tool] >= 0)
            continue;
        int pick = -1;
        if (tool < filament_count && !taken[tool])
            pick = int(tool);
        else
            for (size_t slot = 0; slot < filament_count && pick < 0; ++slot)
                if (!taken[slot])
                    pick = int(slot);
        if (pick >= 0) {
            taken[pick]        = true;
            slot_of_tool[tool] = pick;
        }
    }
    slot_of_tool.insert(slot_of_tool.end(), overflow.begin(), overflow.end());
    return slot_of_tool;
}

FilamentCompaction build_filament_compaction(const ModelFilaments& filaments, const std::vector<int>& demoted,
                                             const DynamicPrintConfig& config, size_t tool_count)
{
    const auto* is_mixed  = config.option<ConfigOptionBools>("filament_is_mixed");
    const auto* comp_strs = config.option<ConfigOptionStrings>("filament_mixed_components");
    const bool  any_mixed = is_mixed != nullptr && comp_strs != nullptr && has_any_mixed_filament(is_mixed->values);

    // Physical slots, surest tier first.
    std::vector<int> order;
    const auto take = [&](const std::vector<unsigned int>& tier) {
        const std::vector<unsigned int> physical = any_mixed ? expand_mixed_filaments(tier, is_mixed->values, comp_strs->values) : tier;
        for (unsigned int slot : physical)
            if (std::find(order.begin(), order.end(), int(slot)) == order.end())
                order.push_back(int(slot));
    };
    FilamentCompaction compaction;
    take(filaments.parts);
    compaction.certain_count = order.size();
    take(filaments.features);
    take(filaments.wipe_tower);
    take(filaments.tool_changes);
    take(filaments.support);

    compaction.used_slots = order;
    std::sort(compaction.used_slots.begin(), compaction.used_slots.end());
    if (compaction.used_slots.empty())
        return compaction;

    const auto*  colours        = config.option<ConfigOptionStrings>("filament_colour");
    const size_t filament_count = std::max(colours == nullptr ? size_t(0) : colours->size(), size_t(compaction.used_slots.back()) + 1);
    const bool takes_mapping = takes_filament_mapping(config);
    // Only where the map assigns the tools does a manual one come before the sync.
    const auto* mode       = config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode");
    const auto* map        = config.option<ConfigOptionInts>("filament_map");
    const bool  manual_map = takes_mapping && mode != nullptr && mode->value == FilamentMapMode::fmmManual && map != nullptr;
    std::vector<int> pinned = manual_map ? map->values : synced_toolheads(config);
    for (int& toolhead : pinned)
        --toolhead;
    const bool any_pinned = std::any_of(pinned.begin(), pinned.end(), [](int toolhead) { return toolhead >= 0; });
    if (!takes_mapping && !any_pinned && size_t(compaction.used_slots.back()) < tool_count)
        return compaction;
    compaction.slot_of_tool = resolve_filament_tools(order, takes_mapping ? std::vector<int>() : pinned, demoted, tool_count, filament_count);
    if (takes_mapping) {
        compaction.extruder_of_tool.assign(compaction.slot_of_tool.size(), -1);
        compaction.changer = !reported_changer_of(config).empty();
        const size_t extruder_count = config.option<ConfigOptionFloats>("nozzle_diameter")->size();
        if (compaction.changer) {
            const auto is_synced = [&](int slot) { return size_t(slot) < pinned.size() && pinned[slot] >= 0 && size_t(pinned[slot]) < extruder_count; };
            if (!manual_map && std::all_of(order.begin(), order.end(), is_synced))
                for (int slot : order)
                    compaction.extruder_of_tool[size_t(compaction.tool_of_slot(slot))] = pinned[slot];
        } else {
            const std::vector<int> slot_of_extruder = resolve_filament_tools(order, pinned, demoted, extruder_count, filament_count);
            for (size_t extruder = 0; extruder < slot_of_extruder.size(); ++extruder) {
                const int slot = slot_of_extruder[extruder];
                // The other slots only fill the holes between used ones.
                if (std::find(order.begin(), order.end(), slot) != order.end())
                    compaction.extruder_of_tool[size_t(compaction.tool_of_slot(slot))] = int(extruder);
            }
        }
    }
    if (any_mixed)
        for (unsigned int slot : filaments.all())
            if (slot < is_mixed->values.size() && is_mixed->values[slot])
                compaction.slot_of_tool.push_back(int(slot));
    for (size_t tool = 0; tool < compaction.slot_of_tool.size(); ++tool)
        if (compaction.slot_of_tool[tool] != int(tool))
            return compaction;
    compaction.slot_of_tool.clear();
    return compaction;
}

// An unused slot becomes 0 (inherit), not whichever filament now holds its number.
static int compacted_1based(const FilamentCompaction& compaction, int filament_1based)
{
    if (filament_1based <= 0)
        return filament_1based;
    const int tool = compaction.tool_of_slot(filament_1based - 1);
    return tool < 0 ? 0 : tool + 1;
}

static void compact_model_config(ModelConfig& model_config, const ModelConfig& source_config, const FilamentCompaction& compaction)
{
    auto compact_key = [&](const char* key) {
        if (const ConfigOption* opt = model_config.option(key)) {
            const int compacted = compacted_1based(compaction, opt->getInt());
            if (compacted != opt->getInt())
                model_config.set(key, compacted);
        }
    };
    compact_key("extruder");
    for (const char* key : s_filament_keys)
        compact_key(key);
    model_config.mirror_timestamp_of(source_config);
}

// An object with no filament of its own prints with filament 1, which the engine reads as tool 0.
// Once filament 1 sits on another tool the object must name that tool.
static void pin_default_object_filament(ModelConfig& model_config, const ModelConfig& source_config, const FilamentCompaction& compaction)
{
    const ConfigOption* opt = model_config.option("extruder");
    if (opt != nullptr && opt->getInt() > 0)
        return;
    const int tool = compaction.tool_of_slot(0);
    if (tool > 0) {
        model_config.set("extruder", tool + 1);
        model_config.mirror_timestamp_of(source_config);
    }
}

// The painting's bitstream can't be remapped in place, so the selector is rebuilt from the mesh.
static void compact_mm_painting(ModelVolume& volume, const ModelVolume& source_volume, const FilamentCompaction& compaction)
{
    if (!volume.is_mm_painted())
        return;

    constexpr size_t max_state = size_t(EnforcerBlockerType::ExtruderMax);
    EnforcerBlockerStateMap state_map;
    for (size_t state = 0; state <= max_state; ++state)
        state_map[state] = EnforcerBlockerType(state);

    bool any_change = false;
    for (size_t tool = 0; tool < compaction.slot_of_tool.size(); ++tool) {
        const size_t from = size_t(compaction.slot_of_tool[tool]) + size_t(EnforcerBlockerType::Extruder1);
        const size_t to   = tool + size_t(EnforcerBlockerType::Extruder1);
        if (from > max_state || from == to)
            continue;
        state_map[from] = EnforcerBlockerType(to);
        any_change      = true;
    }
    if (!any_change)
        return;

    TriangleSelector selector(volume.mesh());
    selector.deserialize(volume.mmu_segmentation_facets.get_data(), true);
    selector.remap_triangle_state(state_map);
    volume.mmu_segmentation_facets.set_data(selector.serialize());
    volume.mmu_segmentation_facets.mirror_timestamp_of(source_volume.mmu_segmentation_facets);
    // get_extruders caches the painted filaments keyed on that timestamp, so with it mirrored the
    // copied cache would keep the project slots. Real timestamps start at 1, so 0 never matches.
    volume.mmuseg_extruders.clear();
    volume.mmuseg_ts = 0;
}

void apply_filament_compaction(Model& model, const Model& source, const FilamentCompaction& compaction)
{
    if (compaction.slot_of_tool.empty())
        return;

    assert(model.objects.size() == source.objects.size());

    for (size_t obj_i = 0; obj_i < model.objects.size(); ++obj_i) {
        ModelObject*       object        = model.objects[obj_i];
        const ModelObject* source_object = source.objects[obj_i];
        assert(object->id() == source_object->id());
        compact_model_config(object->config, source_object->config, compaction);
        pin_default_object_filament(object->config, source_object->config, compaction);
        for (auto& layer_range : object->layer_config_ranges)
            compact_model_config(layer_range.second, source_object->layer_config_ranges.at(layer_range.first), compaction);
        assert(object->volumes.size() == source_object->volumes.size());
        for (size_t vol_i = 0; vol_i < object->volumes.size(); ++vol_i) {
            ModelVolume&       volume        = *object->volumes[vol_i];
            const ModelVolume& source_volume = *source_object->volumes[vol_i];
            compact_model_config(volume.config, source_volume.config, compaction);
            compact_mm_painting(volume, source_volume, compaction);
        }
    }

    for (auto& plate_gcodes : model.plates_custom_gcodes)
        for (CustomGCode::Item& item : plate_gcodes.second.gcodes)
            if (item.type == CustomGCode::Type::ToolChange)
                item.extruder = compacted_1based(compaction, item.extruder);
}

// Preset::filament_options() plus filament-indexed vectors that live outside the filament preset.
static const std::vector<std::string>& filament_indexed_keys()
{
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> out = Preset::filament_options();
        for (const char* extra : { "filament_colour", "filament_multi_colour", "filament_settings_id",
                                   "filament_ids", "filament_self_index", "filament_synced_toolhead",
                                   "filament_is_mixed", "filament_mixed_components",
                                   "filament_mixed_sublayer_ratios", "filament_mixed_gradient",
                                   "filament_mixed_gradient_range", "filament_mixed_gradient_curve",
                                   "filament_mixed_gradient_per_part" })
            out.emplace_back(extra);
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [](const std::string& key) {
                                     return key == "compatible_prints" || key == "compatible_printers" ||
                                            key == "compatible_prints_condition" ||
                                            key == "compatible_printers_condition";
                                 }),
                  out.end());
        return out;
    }();
    return keys;
}

void apply_filament_compaction(DynamicPrintConfig& config, const FilamentCompaction& compaction)
{
    if (compaction.slot_of_tool.empty())
        return;

    const ConfigOptionStrings* colours = config.option<ConfigOptionStrings>("filament_colour");
    const size_t old_count = colours == nullptr ? 0 : colours->size();
    const size_t new_count = compaction.slot_of_tool.size();
    if (new_count > old_count)
        return;
    // A filler tool (-1) copies the column of the slot project_slot_of_tool() reports for it.
    const auto source_slot = [&compaction](size_t tool) { return size_t(compaction.project_slot_of_tool(int(tool))); };

    std::vector<std::string> keys = filament_indexed_keys();
    // The plate's map of a printer that takes one is per filament too; elsewhere it already chose the tools.
    if (!compaction.extruder_of_tool.empty())
        keys.insert(keys.end(), { "filament_map", "filament_volume_map", "filament_nozzle_map" });
    for (const std::string& key : keys) {
        ConfigOption* opt = config.option(key, false);
        if (opt == nullptr || !opt->is_vector())
            continue;
        auto* vec = static_cast<ConfigOptionVectorBase*>(opt);
        // Leave vectors not sized per filament (e.g. per-extruder ones) alone.
        if (vec->size() != old_count)
            continue;
        const std::unique_ptr<ConfigOption> source(vec->clone());
        for (size_t tool = 0; tool < new_count; ++tool)
            vec->set_at(source.get(), tool, source_slot(tool));
        vec->resize(new_count);
    }

    // Components are 1-based project numbers; a used mix makes each component used, so all have a tool.
    if (auto* comps = config.option<ConfigOptionStrings>("filament_mixed_components"); comps != nullptr && comps->size() == new_count)
        for (std::string& list : comps->values) {
            std::string renumbered;
            for (unsigned int component : parse_mixed_components(list))
                renumbered += (renumbered.empty() ? "" : ",") + std::to_string(compacted_1based(compaction, int(component)));
            list = renumbered;
        }

    // One f x f block (row = from, column = to) per head.
    if (auto* matrix = config.option<ConfigOptionFloats>("flush_volumes_matrix");
        matrix != nullptr && matrix->size() > 0 && matrix->size() % (old_count * old_count) == 0) {
        const size_t        heads = matrix->size() / (old_count * old_count);
        std::vector<double> gathered(heads * new_count * new_count, 0.);
        for (size_t head = 0; head < heads; ++head) {
            const size_t src_base = head * old_count * old_count;
            const size_t dst_base = head * new_count * new_count;
            for (size_t row = 0; row < new_count; ++row)
                for (size_t col = 0; col < new_count; ++col)
                    gathered[dst_base + row * new_count + col] =
                        matrix->values[src_base + source_slot(row) * old_count + source_slot(col)];
        }
        matrix->values = std::move(gathered);
    }
    // flush_volumes_vector carries a fixed group of entries per filament (the load/unload pair).
    if (auto* vector = config.option<ConfigOptionFloats>("flush_volumes_vector");
        vector != nullptr && vector->size() > 0 && vector->size() % old_count == 0) {
        const size_t        per_filament = vector->size() / old_count;
        std::vector<double> gathered(per_filament * new_count, 0.);
        for (size_t tool = 0; tool < new_count; ++tool)
            for (size_t entry = 0; entry < per_filament; ++entry)
                gathered[tool * per_filament + entry] =
                    vector->values[source_slot(tool) * per_filament + entry];
        vector->values = std::move(gathered);
    }

    auto compact_scalar = [&](const char* key) {
        if (auto* opt = config.option<ConfigOptionInt>(key); opt != nullptr)
            opt->value = compacted_1based(compaction, opt->value);
    };
    for (const char* key : s_filament_keys)
        compact_scalar(key);
    compact_scalar("wipe_tower_filament");
}

void set_planned_filament_map(DynamicPrintConfig& config, const FilamentCompaction& compaction)
{
    if (!compaction.plans_extruders())
        return;
    const auto*      colours    = config.option<ConfigOptionStrings>("filament_colour");
    const auto*      nozzles    = config.option<ConfigOptionFloats>("nozzle_diameter");
    const int        extruders  = nozzles == nullptr ? 1 : int(nozzles->size());
    std::vector<int> map(std::max(colours == nullptr ? size_t(0) : colours->size(), compaction.extruder_of_tool.size()), 1);
    for (size_t tool = 0; tool < compaction.extruder_of_tool.size(); ++tool)
        if (const int extruder = compaction.extruder_of_tool[tool]; extruder >= 0 && extruder < extruders)
            map[tool] = extruder + 1;
    // A mixed slot prints from its components; the first one's nozzle stands for it.
    const auto* is_mixed   = config.option<ConfigOptionBools>("filament_is_mixed");
    const auto* components = config.option<ConfigOptionStrings>("filament_mixed_components");
    if (is_mixed != nullptr && components != nullptr)
        for (size_t slot = 0; slot < std::min({ map.size(), is_mixed->size(), components->size() }); ++slot)
            if (is_mixed->values[slot])
                if (const auto parts = parse_mixed_components(components->values[slot]); !parts.empty() && parts.front() >= 1 && parts.front() <= map.size())
                    map[slot] = map[parts.front() - 1];
    set_filament_maps(config, map, FilamentMapMode::fmmManual);
}

} // namespace Slic3r
