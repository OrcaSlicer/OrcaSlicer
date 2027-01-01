#include "SelectionClipboardFilaments.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "SelectionClipboard.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <tuple>
#include <variant>
#include <vector>

namespace Slic3r {
namespace {

constexpr const char* physical_keys[] = {"support_filament", "support_interface_filament", "brim_filament_id"};
constexpr int slot_limit = static_cast<int>(EnforcerBlockerType::ExtruderMax);

template<class Selection, class F> void visit_configs(Selection& selection, const F& f)
{
    if (auto* geometry = std::get_if<ClipboardGeometry>(&selection)) {
        for (const auto& [id, material] : geometry->model.materials)
            f(material->config, true);
        for (auto* object : geometry->model.objects) {
            // A parts paste keeps the destination object's overrides and height ranges.
            if (geometry->mode == ClipboardGeometry::Mode::Objects) {
                f(object->config, true);
                for (auto& [range, config] : object->layer_config_ranges)
                    f(config, true);
            }
            for (auto* volume : object->volumes)
                f(volume->config, true);
        }
    } else if (auto* ranges = std::get_if<ClipboardHeightRanges>(&selection)) {
        for (auto& [range, config] : ranges->ranges)
            f(config, true);
    } else if (auto* settings = std::get_if<ClipboardProcessSettings>(&selection)) {
        f(settings->config, false); // Process settings paste keeps the target's extruder override.
    }
}

bool same_physical(const ClipboardFilament& a, const ClipboardFilament& b)
{
    return !a.mixed && !b.mixed && a.preset == b.preset && a.type == b.type && a.colour == b.colour;
}

bool same_blend(const ClipboardFilament& source, const ClipboardFilament& target, const std::map<int, int>& components)
{
    if (!source.mixed || !target.mixed || source.components.size() != target.components.size() ||
        source.components.empty() || source.gradient != target.gradient)
        return false;
    for (size_t i = 0; i < source.components.size(); ++i) {
        const auto old = source.components[i];
        if (old == 0 || old > unsigned(slot_limit))
            return false;
        const auto it = components.find(static_cast<int>(old) - 1);
        if (it == components.end() || unsigned(it->second + 1) != target.components[i])
            return false;
    }
    if (source.gradient)
        return source.gradient_range == target.gradient_range && source.gradient_curve == target.gradient_curve &&
            source.per_part == target.per_part;
    return parse_mixed_ratios(source.ratios, source.components.size()) ==
           parse_mixed_ratios(target.ratios, target.components.size());
}

template<class Matches> int unique_match(const std::vector<ClipboardFilament>& target, const Matches& matches)
{
    int match = -1;
    for (size_t i = 0; i < target.size() && i < size_t(slot_limit); ++i)
        if (matches(target[i])) {
            if (match >= 0)
                return -1;
            match = static_cast<int>(i);
        }
    return match;
}

} // namespace

bool ClipboardFilament::operator==(const ClipboardFilament& other) const
{
    return std::tie(preset, type, colour, mixed, components, ratios, gradient, gradient_range, gradient_curve, per_part) ==
           std::tie(other.preset, other.type, other.colour, other.mixed, other.components, other.ratios,
                    other.gradient, other.gradient_range, other.gradient_curve, other.per_part);
}

ClipboardFilamentReferences selection_filament_references(const SelectionClipboard& selection)
{
    ClipboardFilamentReferences result;
    visit_configs(selection, [&](const auto& config, bool include_extruder) {
        auto collect = [&](const char* key, bool physical) {
            if (!config.has(key))
                return;
            const int slot = config.opt_int(key);
            if (slot > 0) {
                result.slots.insert(slot - 1);
                if (physical)
                    result.physical_only.insert(slot - 1);
            }
        };
        if (include_extruder)
            collect("extruder", false);
        for (const char* key : feature_filament_keys)
            collect(key, false);
        for (const char* key : physical_keys)
            collect(key, true);
    });
    if (const auto* geometry = std::get_if<ClipboardGeometry>(&selection)) {
        for (const ModelObject* object : geometry->model.objects) {
            if (geometry->mode == ClipboardGeometry::Mode::Objects && (!object->config.has("extruder") || object->config.extruder() == 0))
                result.slots.insert(0);
            for (const ModelVolume* volume : object->volumes)
                for (const auto state : TriangleSelector::extract_used_facet_states(volume->mmu_segmentation_facets.get_data()))
                    if (state != EnforcerBlockerType::NONE)
                        result.slots.insert(static_cast<int>(state) - 1);
        }
    }
    return result;
}

std::map<int, int> match_selection_filaments(const ClipboardFilamentReferences& references,
                                             const std::vector<ClipboardFilament>& source,
                                             const std::vector<ClipboardFilament>& target, bool keep_unmatched_slots)
{
    std::map<int, int> physical;
    for (size_t i = 0; i < source.size() && i < size_t(slot_limit); ++i) {
        if (source[i].mixed)
            continue;
        const int match = unique_match(target, [&](const auto& slot) { return same_physical(source[i], slot); });
        if (match >= 0)
            physical.emplace(static_cast<int>(i), match);
    }

    std::map<int, int> result;
    for (const int from : references.slots) {
        if (from < 0 || from >= slot_limit || size_t(from) >= source.size())
            continue;
        if (source[from].mixed) {
            if (references.physical_only.count(from) == 0) {
                const int match = unique_match(target, [&](const auto& slot) { return same_blend(source[from], slot, physical); });
                if (match >= 0)
                    result.emplace(from, match);
            }
        } else if (const auto it = physical.find(from); it != physical.end()) {
            result.emplace(*it);
        }
        if (keep_unmatched_slots && size_t(from) < target.size() &&
            (references.physical_only.count(from) == 0 || !target[from].mixed))
            result.try_emplace(from, from);
    }
    return result;
}

std::vector<int> eligible_clipboard_filament_slots(int from, const ClipboardFilamentReferences& references,
                                                   const std::vector<ClipboardFilament>& target)
{
    std::vector<int> choices;
    for (size_t i = 0; i < target.size(); ++i)
        if (!target[i].mixed || references.physical_only.count(from) == 0)
            choices.push_back(static_cast<int>(i));
    return choices;
}

bool remap_selection_filaments(SelectionClipboard& selection, const std::map<int, int>& mapping,
                               const std::vector<ClipboardFilament>& target)
{
    const auto references = selection_filament_references(selection);
    std::map<int, int> used;
    for (const int from : references.slots) {
        const auto it = mapping.find(from);
        if (from < 0 || from >= slot_limit || it == mapping.end() || it->second < 0 ||
            it->second >= slot_limit || size_t(it->second) >= target.size() ||
            (references.physical_only.count(from) != 0 && target[it->second].mixed))
            return false;
        used.emplace(*it);
    }

    const bool geometry_payload = std::holds_alternative<ClipboardGeometry>(selection);
    visit_configs(selection, [&](auto& config, bool include_extruder) {
        if (!geometry_payload) {
            if (include_extruder)
                remap_filament_option(config, "extruder", used);
            remap_feature_filaments(config, used);
        }
        for (const char* key : physical_keys)
            remap_filament_option(config, key, used);
    });
    if (auto* geometry = std::get_if<ClipboardGeometry>(&selection)) {
        remap_model_filament_slots(geometry->model, used);
        if (geometry->mode == ClipboardGeometry::Mode::Objects)
            for (ModelObject* object : geometry->model.objects)
                if ((!object->config.has("extruder") || object->config.extruder() == 0))
                    object->config.set("extruder", used.at(0) + 1);
    }
    return true;
}

} // namespace Slic3r
