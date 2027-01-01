#ifndef slic3r_PrintConfigOverrides_hpp_
#define slic3r_PrintConfigOverrides_hpp_

#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;

// One install-level override of a print setting: the option key and the value the machine's owner
// wants every slice to use, whatever the printer profile, the loaded project or the plate says.
// The settings file (OrcaSlicer.conf) owns these, never a preset or a 3MF, so switching profiles,
// importing somebody else's project or upgrading the app cannot turn an override back off.
struct ConfigOverride
{
    std::string key;
    std::string value;
};

using ConfigOverrides = std::vector<ConfigOverride>;

// Parses the text AppConfig stores for "print_config_overrides". Entries are separated by ';' or
// by a newline; the first '=' of an entry splits key and value; whitespace around either is
// ignored. A separator that belongs to the value (a comment in start_gcode, a line break in a
// g-code value) is written escaped, '\;' and '\n' or '\r', and decoded here. An entry without '='
// is kept with an empty value so that apply_config_overrides() can report it instead of dropping
// it in silence.
ConfigOverrides parse_config_overrides(const std::string& serialized);

// The form AppConfig keeps in the settings file; empty overrides serialize to an empty string.
// serialize_config_overrides() escapes what parse_config_overrides() decodes, so a value survives
// a round trip through the file the way it was written.
std::string serialize_config_overrides(const ConfigOverrides& overrides);

// What one apply_config_overrides() call did with a configuration, so a caller can tell the user
// why a setting did not take effect instead of leaving it silently out.
struct ConfigOverrideOutcome
{
    // Keys written into the configuration.
    std::vector<std::string> applied;
    // "key: reason" for every entry that was not written.
    std::vector<std::string> skipped;

    bool empty() const { return applied.empty() && skipped.empty(); }
};

// Writes the overrides into the configuration. A name no print setting has, a value the setting
// cannot take and a key that only names a printer or a profile (see the refused list in the
// source) are reported in outcome.skipped and left out; nothing else in the configuration is
// touched. Unlike a profile, an override wins: it is written after the presets, the project and
// the plate have had their say.
ConfigOverrideOutcome apply_config_overrides(DynamicPrintConfig& config, const ConfigOverrides& overrides);

// The overrides of this installation, kept here so that the slicing core never reads the settings
// file itself. AppConfig publishes them when the file is loaded and when either key changes.
void                set_global_config_overrides(const ConfigOverrides& overrides);
ConfigOverrides     global_config_overrides();

// apply_config_overrides() with the published overrides, logging what it applied and what it
// skipped. Print::apply() calls it: the one place every slicing path - the editor, the headless
// "--slice" run and the calibration wizards - passes through, so all of them obey the overrides
// without knowing about them.
ConfigOverrideOutcome apply_global_config_overrides(DynamicPrintConfig& config);

} // namespace Slic3r

#endif // slic3r_PrintConfigOverrides_hpp_