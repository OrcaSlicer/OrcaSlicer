// Regression test for the "option in def + UI but missing from preset key list"
// crash class.
//
// The print preset's DynamicPrintConfig is seeded with only the keys returned by
// Preset::print_options() (PresetBundle.cpp). A field added to PrintRegionConfig
// or PrintObjectConfig and registered via print_config_def plus a TabPrint
// optgroup, but left out of print_options(), still gets its control built; on tab
// activation reload_config -> get_config_value dispatches to opt_bool/opt_int on a
// DynamicPrintConfig with no entry for the key, and the accessor null-derefs the
// result of option<T>(key).
//
// The invariant asserted here is the inverse: every key declared on
// PrintRegionConfig and PrintObjectConfig appears in Preset::print_options() or
// Preset::filament_options(), the two preset key lists that seed a print preset's
// DynamicConfig.

#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "libslic3r/Config.hpp"
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <tbb/blocked_range.h>
#include <tbb/concurrent_vector.h>
#include <tbb/parallel_for.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace Slic3r;

namespace {

// Deprecated keys renamed in handle_legacy() (ironing_direction ->
// ironing_angle, wall_infill_order -> wall_sequence); neither is in a
// preset list. Register new options in a preset list, not here.
const std::set<std::string> kDeprecatedRegionFields = {
    "ironing_direction",
    "wall_infill_order",
};

void check_keys_are_in_a_preset(const t_config_option_keys& keys, const std::string& class_name)
{
    REQUIRE_FALSE(keys.empty());
    const auto& print_options    = Preset::print_options();
    const auto& filament_options = Preset::filament_options();
    const std::set<std::string> in_print(print_options.begin(), print_options.end());
    const std::set<std::string> in_filament(filament_options.begin(), filament_options.end());
    for (const std::string& key : keys) {
        DYNAMIC_SECTION(class_name << "::" << key)
        {
            INFO("'" << key << "' on " << class_name
                     << " is missing from "
                        "Preset::print_options()/filament_options(); add it to "
                        "s_Preset_print_options (or s_Preset_filament_options) in Preset.cpp.");
            const bool registered = in_print.count(key) || in_filament.count(key) || kDeprecatedRegionFields.count(key);
            REQUIRE(registered);
        }
    }
}

} // namespace

// Bodies are laid out like the rest of the test suite rather than collapsed
// onto the brace line.
// clang-format off
TEST_CASE("Every PrintRegionConfig field is registered in a preset key list", "[Preset][Config]")
{
    check_keys_are_in_a_preset(PrintRegionConfig::defaults().keys(), "PrintRegionConfig");
}

TEST_CASE("Every PrintObjectConfig field is registered in a preset key list", "[Preset][Config]")
{
    check_keys_are_in_a_preset(PrintObjectConfig::defaults().keys(), "PrintObjectConfig");
}

// Load each profile through the real loader, since handle_legacy() rewrites values that are out of
// range as written.
TEST_CASE("Every bundled profile value is within its option's declared range", "[Preset][Config]")
{
    const boost::filesystem::path profiles_dir(PROFILES_DIR);
    if (!boost::filesystem::is_directory(profiles_dir)) {
        // SUCCEED rather than SKIP, which ctest counts as a failure here.
        SUCCEED("shipped profiles not present in this checkout: " << profiles_dir.string());
        return;
    }

    // Presets start at depth 2, in <Vendor>/<machine|filament|process>/, and several vendors group
    // them further into brand or series subfolders. The two levels above hold no presets.
    std::vector<boost::filesystem::path> files;
    for (boost::filesystem::recursive_directory_iterator it(profiles_dir), end; it != end; ++ it)
        if (it.depth() >= 2 && it->path().extension() == ".json")
            files.push_back(it->path());
    REQUIRE(files.size() > 10000);

    tbb::concurrent_vector<std::string> violations;
    tbb::concurrent_vector<std::string> rejected;
    std::atomic<size_t>                 loaded{0};
    tbb::parallel_for(tbb::blocked_range<size_t>(0, files.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i != range.end(); ++ i) {
            DynamicPrintConfig                 config;
            ConfigSubstitutionContext          substitutions{ForwardCompatibilitySubstitutionRule::Enable};
            std::map<std::string, std::string> key_values;
            std::string                        reason;
            // load_inherits_to_config = false keeps `inherits` and `include` out of the config.
            if (config.load_from_json(files[i].string(), substitutions, false, key_values, reason) != 0) {
                rejected.push_back(boost::filesystem::relative(files[i], profiles_dir).generic_string() + ": " + reason);
                continue;
            }
            // A preset folder may also hold plain data files, whose config the loader leaves empty.
            if (config.keys().empty())
                continue;
            ++ loaded;
            for (const auto &kv : validate_option_ranges(config))
                violations.push_back(boost::filesystem::relative(files[i], profiles_dir).generic_string() + ": " + kv.first + ": " + kv.second);
        }
    });
    // Most files must have produced a config, or the range check passes vacuously.
    REQUIRE(loaded > files.size() * 9 / 10);

    // Without this, the empty-config skip above takes a file that never parsed for a data file.
    if (!rejected.empty()) {
        std::vector<std::string> unreadable(rejected.begin(), rejected.end());
        std::sort(unreadable.begin(), unreadable.end());
        std::string failures;
        for (const std::string &file : unreadable)
            failures += "\n  " + file;
        FAIL("the loader rejected these profiles:" << failures);
    }

    // A scoped INFO per violation would be destroyed before the assertion.
    std::vector<std::string> sorted(violations.begin(), violations.end());
    std::sort(sorted.begin(), sorted.end());
    std::string report;
    for (const std::string &violation : sorted)
        report += "\n  " + violation;
    INFO("Widen the option's min/max in PrintConfig.cpp if the value is legitimate, otherwise correct"
         " the profile and bump its bundle version." << report);
    CHECK(violations.empty());
}
// clang-format on
