#include "SelectionClipboardApply.hpp"

#include "Config.hpp"
#include "PrintConfig.hpp"
#include "SelectionClipboard.hpp"

namespace Slic3r {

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
