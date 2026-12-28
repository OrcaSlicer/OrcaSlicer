#include "SelectionClipboardApply.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "SelectionClipboard.hpp"

#include <algorithm>
#include <optional>
#include <vector>

namespace Slic3r {

std::optional<Vec2d> clipboard_paste_center(const Polygon& bed, const Vec2d& start, const Vec2d& size,
                                           const std::vector<BoundingBoxf3>& occupied)
{
    if (bed.empty())
        return {};

    // A center is usable when every corner of the group's box fits on the plate.
    // Shifting its outline also handles round and polygonal plates.
    const Vec2d half = 0.5 * size;
    Polygons centers{bed};
    const BoundingBoxf footprint(-half, half);
    for (int i = 0; i < 4; ++i) {
        Polygons shifted{bed};
        shifted.front().translate(Point::new_scale(-footprint[i]));
        centers = intersection(centers, shifted);
        if (centers.empty())
            return {};
    }

    // Exclude every position where the box would touch any existing instance.
    // A center-point check alone permits a small copy to overlap a larger object.
    const Vec2d clearance = half + Vec2d::Ones();
    Polygons blocked;
    for (const auto& box : occupied)
        if (box.defined)
            blocked.emplace_back(BoundingBox(Point::new_scale(box.min.head<2>() - clearance),
                                             Point::new_scale(box.max.head<2>() + clearance)).polygon());

    const ExPolygons free = diff_ex(centers, blocked);
    if (free.empty())
        return {};
    const Point from = Point::new_scale(start);
    if (std::any_of(free.begin(), free.end(), [&](const auto& region) { return region.contains(from); }))
        return start;
    return unscale(projection_onto(free, from));
}

DynamicPrintConfig clipboard_target_config(const ClipboardProcessSettings& settings, ClipboardProcessSettings::Level level,
                                           const ModelConfig& target, const ModelConfig& parent,
                                           const DynamicPrintConfig& global, const t_config_option_keys& part_keys)
{
    using Level = ClipboardProcessSettings::Level;
    DynamicPrintConfig result;
    if (level == Level::Object) {
        result = settings.config;
    } else {
        // Parts and ranges inherit the destination object's overrides. Cancel any extra
        // region overrides on that parent without adding object-only keys to the child.
        for (const auto& key : part_keys) {
            const ConfigOption* desired = settings.config.option(key);
            const ConfigOption* inherited = parent.option(key);
            if (!desired && !inherited)
                continue;
            if (!desired)
                desired = global.option(key);
            if (!inherited)
                inherited = global.option(key);
            if (desired && (!inherited || *desired != *inherited))
                result.set_key_value(key, desired->clone());
        }
        // Range rows require an explicit height, including when equal to the parent.
        if (level == Level::HeightRange) {
            const ConfigOption* height = settings.config.option("layer_height");
            if (!height)
                height = target.option("layer_height");
            if (!height)
                height = parent.option("layer_height");
            if (!height)
                height = global.option("layer_height");
            if (height)
                result.set_key_value("layer_height", height->clone());
        }
    }
    if (const auto* extruder = target.option("extruder"))
        result.set_key_value("extruder", extruder->clone());
    else
        result.erase("extruder");
    return result;
}

} // namespace Slic3r
