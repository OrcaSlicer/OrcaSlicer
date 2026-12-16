#include "Machine.hpp"

#include "Config.hpp"
#include "PrintConfig.hpp"

#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r {

Machine Machine::resolve(const ConfigBase &config)
{
    // By value, so a static PrintConfig (ConfigOptionEnum<T>) and a DynamicConfig built from presets
    // (ConfigOptionEnumGeneric) answer alike.
    if (const ConfigOption *family = config.option("machine_family"); family != nullptr && family->type() == coEnum) {
        switch (static_cast<MachineFamilySetting>(family->getInt())) {
        case MachineFamilySetting::Bambu: return Machine{MachineFamily::Bambu};
        case MachineFamilySetting::Generic: return Machine{MachineFamily::Generic};
        case MachineFamilySetting::Auto: break;
        }
    }
    const auto *model = dynamic_cast<const ConfigOptionString *>(config.option("printer_model"));
    return from_bambu_flag(model != nullptr && boost::starts_with(model->value, "Bambu Lab"));
}

bool Machine::has_multiple_bed_types(const ConfigBase &printer_config) const
{
    if (always_has_multiple_bed_types())
        return true;
    const auto *option = dynamic_cast<const ConfigOptionBool *>(printer_config.option("support_multi_bed_types"));
    return option != nullptr && option->value;
}

} // namespace Slic3r
