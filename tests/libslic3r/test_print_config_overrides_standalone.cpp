#include "libslic3r/PrintConfigOverrides.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include <cassert>
#include <system_error>
#include <string_view>
#include <iostream>

namespace Slic3r {

// The real table is defined in PrintConfig.cpp; this test supplies a four-entry one so that only
// the parsing and application logic is exercised.
static PrintConfigDef make_test_config_def()
{
    PrintConfigDef defs;
    auto add = [&defs](const char* key, ConfigOption* def) {
        ConfigOptionDef d;
        d.type = def->type();
        d.default_value.reset(def);
        defs.options[key] = d;
    };
    add("reduce_infill_retraction", new ConfigOptionBool(false));
    add("enable_arc_fitting", new ConfigOptionBool(true));
    add("raft_layers", new ConfigOptionInt(3));
    add("z_hop", new ConfigOptionFloat(0.4));
    return defs;
}

const PrintConfigDef print_config_def = make_test_config_def();

// Config.cpp links against the real one, which drags in the filesystem layer.
std::error_code write_file_atomically(const std::string&, std::initializer_list<std::string_view>, bool) { return {}; }
std::string header_slic3r_generated() { return std::string(); }
CNumericLocalesSetter::CNumericLocalesSetter() {}
CNumericLocalesSetter::~CNumericLocalesSetter() {}
namespace I18N { translate_fn_type translate_fn = nullptr; }
bool is_gcode_file(const std::string&) { return false; }
bool is_json_file(const std::string&) { return false; }
PrintConfigDef::PrintConfigDef() {}
void PrintConfigDef::handle_legacy(t_config_option_key&, std::string&) {}
void PrintConfigDef::handle_legacy_composite(DynamicPrintConfig&) {}
std::string float_to_string_decimal_point(double, int) { return std::string(); }
} // namespace Slic3r

namespace boost { namespace nowide {
int setenv(const char*, const char*, int) { return 0; }
} }

namespace Slic3r {

} // namespace Slic3r

using namespace Slic3r;

int main()
{
    auto parsed = parse_config_overrides(" reduce_infill_retraction = off ;\nz_hop=0.8;;\nbroken; raft_layers=5");
    assert(parsed.size() == 4);
    assert(parsed[0].key == "reduce_infill_retraction" && parsed[0].value == "off");
    assert(parsed[1].key == "z_hop" && parsed[1].value == "0.8");
    assert(parsed[2].key == "broken" && parsed[2].value.empty());
    assert(parsed[3].key == "raft_layers" && parsed[3].value == "5");
    assert(serialize_config_overrides(parsed) == "reduce_infill_retraction=off;z_hop=0.8;broken=;raft_layers=5");
    assert(parse_config_overrides(serialize_config_overrides(parsed)).size() == 4);
    assert(parse_config_overrides("").empty() && parse_config_overrides(" ; ;\n").empty());

    DynamicPrintConfig cfg;
    cfg.set_key_value("reduce_infill_retraction", new ConfigOptionBool(true));
    cfg.set_key_value("z_hop", new ConfigOptionFloat(0.2));
    cfg.set_key_value("raft_layers", new ConfigOptionInt(3));
    cfg.set_key_value("enable_arc_fitting", new ConfigOptionBool(true));

    auto outcome = apply_config_overrides(cfg, {
        {"reduce_infill_retraction", "no"},
        {"z_hop", "1.25"},
        {"nope", "1"},
        {"printer_settings_id", "X"},
        {"raft_layers", "many"},
        {"enable_arc_fitting", ""},
    });
    assert(cfg.option<ConfigOptionBool>("reduce_infill_retraction")->value == false);
    assert(cfg.option<ConfigOptionFloat>("z_hop")->value == 1.25);
    assert(!cfg.has("nope") && !cfg.has("printer_settings_id"));
    assert(cfg.option<ConfigOptionInt>("raft_layers")->value == 3);
    assert(cfg.option<ConfigOptionBool>("enable_arc_fitting")->value == true);
    assert(outcome.applied.size() == 2 && outcome.skipped.size() == 4);
    for (const auto& s : outcome.skipped) std::cout << "  skip " << s << "\n";

    set_global_config_overrides(parse_config_overrides("raft_layers=7"));
    auto g = apply_global_config_overrides(cfg);
    assert(g.applied.size() == 1 && cfg.option<ConfigOptionInt>("raft_layers")->value == 7);
    set_global_config_overrides({});
    assert(apply_global_config_overrides(cfg).empty());

    std::cout << "all assertions passed\n";
    return 0;
}
