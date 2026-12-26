#ifndef slic3r_PrintConfigOverrides_hpp_
#define slic3r_PrintConfigOverrides_hpp_

#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;

// An install-level override of one print setting: the option key and the value the machine's
// owner wants every slice to use, whatever profile, project or plate configuration says.
struct ConfigOverride
{
    std::string key;
    std::string value;
};

using ConfigOverrides = std::vector<ConfigOverride>;

// "reduce_infill_retraction=false; z_hop=0.4" <-> entries. Names are not validated here, so a typo
// survives a reload of the settings file and can still be reported to the user at slice time.
// Entries are separated by ';' or by a newline, the first '=' of an entry splits its value, and
// whitespace around both is ignored. A separator that belongs to the value, as in start_gcode, is
// written escaped ('\\;', '\\n'), and serialize_config_overrides() escapes it again. An entry without
// '=' is kept with an empty value so that apply_config_overrides() can report it.
ConfigOverrides parse_config_overrides(const std::string& serialized);

// The form AppConfig keeps in OrcaSlicer.conf. Empty overrides serialize to an empty string.
std::string serialize_config_overrides(const ConfigOverrides& overrides);

// What one call did with a configuration, so the caller can tell the user why a setting did not
// take effect instead of silently dropping it.
struct ConfigOverrideOutcome
{
    // Keys written into the configuration.
    std::vector<std::string> applied;
    // "key: reason" for every entry that was not written.
    std::vector<std::string> skipped;

    bool empty() const { return applied.empty() && skipped.empty(); }
};

// Writes the overrides into the configuration. An unknown option name, an unparsable value and an
// option that would change the state the slice depends on (see the rejected list in the source)
// are skipped with a reason. Nothing else in the configuration is touched.
ConfigOverrideOutcome apply_config_overrides(DynamicPrintConfig& config, const ConfigOverrides& overrides);

// The overrides of this installation, kept here so that the slicing core does not need the GUI's
// AppConfig. AppConfig publishes them when OrcaSlicer.conf is loaded or its key changes.
void set_global_config_overrides(const ConfigOverrides& overrides);
ConfigOverrides global_config_overrides();

// apply_config_overrides() with the published overrides. Called by Print::apply(), the one place
// every slice passes through, so the editor, `orca-slicer --slice` and the calibration wizards all
// obey them without knowing about them.
ConfigOverrideOutcome apply_global_config_overrides(DynamicPrintConfig& config);

} // namespace Slic3r

#endif // slic3r_PrintConfigOverrides_hpp_
