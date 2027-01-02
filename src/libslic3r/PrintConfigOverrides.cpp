#include "PrintConfigOverrides.hpp"

#include "Config.hpp"
#include "PrintConfig.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <exception>
#include <iterator>
#include <mutex>
#include <string>

namespace Slic3r {

namespace {

// Trims spaces and tabs, which are formatting around a value, and nothing else: the line breaks a
// g-code value carries once its escapes are decoded are its content.
std::string trimmed_horizontal(const std::string& s)
{
    const auto horizontal = [](unsigned char c) { return c == ' ' || c == '\t'; };
    const auto first = std::find_if_not(s.begin(), s.end(), horizontal);
    const auto last  = std::find_if_not(s.rbegin(), s.rend(), horizontal).base();
    return first < last ? std::string(first, last) : std::string();
}

// Decodes the escapes serialize_config_overrides() writes. It runs after the serialized text has
// been trimmed, otherwise trimming eats the line breaks a value such as "\nG28; home\n" begins
// and ends with.
std::string unescaped(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char escaped = raw[++i];
            if (escaped != 'n' && escaped != 'r' && escaped != ';' && escaped != '\\')
                out += '\\';
            out += escaped == 'n' ? '\n' : escaped == 'r' ? '\r' : escaped;
        } else
            out += raw[i];
    }
    return out;
}

// Keys a user may not force from the settings file. They say which printer and which profiles a
// slice was started with rather than how to print it; overriding them under the editor's preset
// bookkeeping, or under a project's stored settings, leaves the two disagreeing about the slice.
bool is_refused_option(const std::string& key)
{
    static const char* refused[] = {
        "printer_technology",
        "printer_model",
        "printer_variant",
        "printer_settings_id",
        "print_settings_id",
        "filament_settings_id",
        "compatible_printers",
        "compatible_printers_condition",
        "compatible_prints",
        "compatible_prints_condition",
        "inherits",
        "default_filament_profile",
        "default_print_profile",
    };
    return std::find(std::begin(refused), std::end(refused), key) != std::end(refused);
}

// Bool options are the ones people write by hand, so accept the words they actually use on top of
// the numbers ConfigOptionBool::deserialize() already understands.
std::string normalize_bool_value(const std::string& value)
{
    std::string lower;
    lower.reserve(value.size());
    std::transform(value.begin(), value.end(), std::back_inserter(lower),
                   [](unsigned char c) { return char(std::tolower(c)); });
    if (lower == "true" || lower == "yes" || lower == "on" || lower == "enable" || lower == "enabled")
        return "1";
    if (lower == "false" || lower == "no" || lower == "off" || lower == "disable" || lower == "disabled")
        return "0";
    return value;
}

} // namespace

ConfigOverrides parse_config_overrides(const std::string& serialized)
{
    ConfigOverrides overrides;
    // Entries accumulate still escaped, exactly as written in the settings file; the escapes are
    // resolved in flush(), after the text has been trimmed.
    std::string entry;
    auto        flush = [&overrides, &entry]() {
        const std::string item = trimmed_horizontal(entry);
        entry.clear();
        if (item.empty())
            return;
        const size_t equal = item.find('=');
        if (equal == std::string::npos) {
            overrides.push_back({trimmed_horizontal(unescaped(item)), std::string()});
            return;
        }
        overrides.push_back({trimmed_horizontal(unescaped(item.substr(0, equal))),
                             trimmed_horizontal(unescaped(item.substr(equal + 1)))});
    };
    for (size_t i = 0; i < serialized.size(); ++i) {
        const char c = serialized[i];
        if (c == '\\' && i + 1 < serialized.size()) {
            // Keep the escape pair together so a '\;' inside a value is not read as a separator.
            entry += c;
            entry += serialized[++i];
        } else if (c == ';' || c == '\n' || c == '\r')
            flush();
        else
            entry += c;
    }
    flush();
    return overrides;
}

std::string serialize_config_overrides(const ConfigOverrides& overrides)
{
    std::string serialized;
    for (const ConfigOverride& override : overrides) {
        if (override.key.empty())
            continue;
        if (!serialized.empty())
            serialized += ';';
        serialized += override.key;
        serialized += '=';
        for (const char c : override.value) {
            switch (c) {
            case '\\': serialized += "\\\\"; break;
            case ';':  serialized += "\\;"; break;
            case '\n': serialized += "\\n"; break;
            case '\r': serialized += "\\r"; break;
            default:   serialized += c; break;
            }
        }
    }
    return serialized;
}

ConfigOverrideOutcome apply_config_overrides(DynamicPrintConfig& config, const ConfigOverrides& overrides)
{
    ConfigOverrideOutcome outcome;
    for (const ConfigOverride& override : overrides) {
        if (override.key.empty())
            continue;
        if (is_refused_option(override.key)) {
            outcome.skipped.push_back(override.key + ": this setting names the printer or the profiles, not the print");
            continue;
        }
        const ConfigOptionDef* def = print_config_def.get(override.key);
        if (def == nullptr) {
            outcome.skipped.push_back(override.key + ": no print setting has this name");
            continue;
        }
        if (override.value.empty()) {
            outcome.skipped.push_back(override.key + ": no value");
            continue;
        }
        std::string value = override.value;
        if (def->type == coBool)
            value = normalize_bool_value(value);
        try {
            // Strict on purpose: a value the setting cannot take is reported here rather than
            // substituted somewhere the user never looks.
            config.set_deserialize_strict(override.key, value);
            outcome.applied.push_back(override.key);
        } catch (const std::exception& error) {
            outcome.skipped.push_back(override.key + ": " + error.what());
        }
    }
    return outcome;
}

namespace {

std::mutex& overrides_mutex()
{
    static std::mutex mutex;
    return mutex;
}

ConfigOverrides& overrides_storage()
{
    static ConfigOverrides overrides;
    return overrides;
}

} // namespace

void set_global_config_overrides(const ConfigOverrides& overrides)
{
    std::lock_guard<std::mutex> lock(overrides_mutex());
    if (serialize_config_overrides(overrides_storage()) == serialize_config_overrides(overrides))
        return;
    overrides_storage() = overrides;
    BOOST_LOG_TRIVIAL(info) << "install-level print overrides: " << serialize_config_overrides(overrides);
}

ConfigOverrides global_config_overrides()
{
    std::lock_guard<std::mutex> lock(overrides_mutex());
    return overrides_storage();
}

ConfigOverrideOutcome apply_global_config_overrides(DynamicPrintConfig& config)
{
    const ConfigOverrides overrides = global_config_overrides();
    if (overrides.empty())
        return ConfigOverrideOutcome();
    const ConfigOverrideOutcome outcome = apply_config_overrides(config, overrides);
    for (const std::string& reason : outcome.skipped)
        BOOST_LOG_TRIVIAL(warning) << "install-level print override skipped, " << reason;
    if (!outcome.applied.empty())
        BOOST_LOG_TRIVIAL(info) << "install-level print overrides applied: " << boost::join(outcome.applied, ", ");
    return outcome;
}

} // namespace Slic3r
