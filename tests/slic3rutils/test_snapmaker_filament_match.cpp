#include <algorithm>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/SnapmakerPrinterAgent.hpp"
#include "slic3r/Utils/SnapmakerProtocol.hpp"
#include "libslic3r/Config.hpp"

using namespace Slic3r;

namespace {

// A standalone filament collection, built the same way PresetBundle builds its own, so the
// matcher can be exercised without loading the shipped profiles or touching a printer.
struct FilamentTestCollection : public PresetCollection
{
    FilamentTestCollection()
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(),
                           static_cast<const PrintRegionConfig &>(FullPrintConfig::defaults()))
    {}
};

struct FilamentSpec
{
    const char *name;
    const char *filament_id;
    const char *filament_type;
    const char *vendor;
    const char *colour;        // "#RRGGBB", as a profile stores it
    const char *inherits = ""; // non-empty makes this a derived user preset
};

// Load the specs into the collection, then stamp the fields the matcher reads. Done in a second
// pass because load_preset() keeps m_presets sorted, so a reference taken during the first pass
// can be left dangling by a later load.
void populate(PresetCollection &filaments, const std::vector<FilamentSpec> &specs)
{
    for (const FilamentSpec &spec : specs) {
        DynamicPrintConfig config(filaments.default_preset().config);
        config.option<ConfigOptionStrings>("filament_type", true)->values           = {spec.filament_type};
        config.option<ConfigOptionStrings>("filament_vendor", true)->values         = {spec.vendor};
        config.option<ConfigOptionStrings>("default_filament_colour", true)->values = {spec.colour};
        config.option<ConfigOptionString>("inherits", true)->value                  = spec.inherits;
        filaments.load_preset(std::string(), spec.name, config, /*select=*/false);
    }
    for (auto it = filaments.begin(); it != filaments.end(); ++it) {
        const auto spec = std::find_if(specs.begin(), specs.end(),
                                       [&](const FilamentSpec &s) { return it->name == s.name; });
        if (spec == specs.end())
            continue;
        it->filament_id   = spec->filament_id;
        it->is_system     = std::string(spec->inherits).empty();
        it->is_default    = false;
        it->is_visible    = true;
        it->is_compatible = true;
    }
}

std::string match(const std::vector<FilamentSpec> &specs, const std::string &vendor,
                  const std::string &type, const std::string &sub_type, const std::string &colour)
{
    FilamentTestCollection filaments;
    populate(filaments, specs);
    return SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(filaments, vendor, type, sub_type,
                                                                               colour);
}

// Two variants of the same vendor and type, as the U1 profiles ship them: the variant lives in the
// preset name, not in filament_type, and only their colours differ.
const std::vector<FilamentSpec> pla_variants{
    {"Snapmaker PLA Basic", "PLA-BASIC", "PLA", "Snapmaker", "#102030"},
    {"Snapmaker PLA Matte", "PLA-MATTE", "PLA", "Snapmaker", "#F0A0B0"},
    {"Snapmaker PLA Silk",  "PLA-SILK",  "PLA", "Snapmaker", "#30F060"},
};

} // namespace

// Orca: a spool reports its variant as a sub type, so a Matte spool must not resolve to whichever
// variant happens to sit nearest in colour - here Basic, which the spool colour matches exactly.
TEST_CASE("A spool's sub type beats a closer colour", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "102030FF") == "PLA-MATTE");
    // With no sub type to go on, colour decides as before.
    CHECK(match(pla_variants, "Snapmaker", "PLA", "", "102030FF") == "PLA-BASIC");
}

// Orca: the printer sends an empty colour for a spool with no tag, and std::stoul threw on it.
TEST_CASE("An unusable spool colour returns no match instead of throwing", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "").empty());
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "not-a-colour").empty());
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Matte", "#").empty());
}

// Orca: a tag's vendor field and a profile's filament_vendor rarely agree exactly. The match is
// case-insensitive and accepts a whole-word containment either way, so a tag that carries the
// whole product name still reaches the vendor's presets.
TEST_CASE("Vendor matching ignores case and accepts a product name in the vendor field", "[Snapmaker]")
{
    const std::vector<FilamentSpec> sunlu{
        {"SUNLU PLA", "SUNLU-PLA", "PLA", "SUNLU", "#102030"},
    };
    CHECK(match(sunlu, "Sunlu", "PLA", "", "102030FF") == "SUNLU-PLA");

    const std::vector<FilamentSpec> anycubic{
        {"Anycubic PLA Basic", "ANY-BASIC", "PLA", "Anycubic", "#102030"},
        {"Anycubic PLA Matte", "ANY-MATTE", "PLA", "Anycubic", "#F0A0B0"},
    };
    // A legacy tag names the whole product in the vendor field and leaves the sub type empty;
    // "Anycubic PLA Basic" still matches the profiles whose vendor is just "Anycubic".
    CHECK(match(anycubic, "Anycubic PLA Basic", "PLA", "", "102030FF") == "ANY-BASIC");
    // With no sub type to go on, the variant named in the vendor field decides, so Basic wins
    // even when Matte is the exact colour match.
    CHECK(match(anycubic, "Anycubic PLA Basic", "PLA", "", "F0A0B0FF") == "ANY-BASIC");
}

// Orca: a finish lives in the preset name - only a handful of profiles put it in filament_type,
// and first_visible_idx_by_type() strips anything after the first space - so the name match is
// what finds it. A silk spool takes the silk preset however far its colour is, and when the
// vendor ships none it falls back to that vendor's nearest preset rather than to no match:
// sync_ams_list() reads an empty filament_id as an empty slot, which drops the spool entirely.
TEST_CASE("A finish sub type is preferred, and falls back within the vendor", "[Snapmaker]")
{
    // Basic is an exact colour match and still loses to the Silk preset the spool asks for.
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Silk", "102030FF") == "PLA-SILK");

    const std::vector<FilamentSpec> no_silk{
        {"Snapmaker PLA Basic", "PLA-BASIC", "PLA", "Snapmaker", "#102030"},
        {"Snapmaker PLA Matte", "PLA-MATTE", "PLA", "Snapmaker", "#F0A0B0"},
    };
    CHECK(match(no_silk, "Snapmaker", "PLA", "Silk", "102030FF") == "PLA-BASIC");
    CHECK(match(no_silk, "Snapmaker", "PLA", "Silk", "F0A0B0FF") == "PLA-MATTE");
}

// Orca: a grade or brand word names the same material, so it stays a preference. A Polar Filament
// "Pure" spool has no "Pure" preset to find - Snapmaker ships Generic PLA, High Speed, Silk and
// Matte for the U1 - and must still resolve by colour rather than coming back empty.
TEST_CASE("A brand sub type stays a preference", "[Snapmaker]")
{
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Pure", "102030FF") == "PLA-BASIC");
    CHECK(match(pla_variants, "Snapmaker", "PLA", "Basic", "30F060FF") == "PLA-BASIC");
}

// Orca: CF10, CF15 and friends are fibre loadings of the same material, so a CF sub type has to
// match them all and colour decides between them. A trailing letter is a different product.
TEST_CASE("A CF sub type matches every CF fibre loading", "[Snapmaker]")
{
    const std::vector<FilamentSpec> cf_presets{
        {"Snapmaker PA12-CF",   "PA12-CF",   "PA12-CF", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PA12-CF10", "PA12-CF10", "PA12-CF", "Snapmaker", "#102030"},
    };
    // Both match the sub type, so the closer colour wins - either way round.
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-CF10");
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF", "F0A0B0FF") == "PA12-CF");
    // And a tag that reports the loading itself still matches the plain -CF preset.
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF10", "F0A0B0FF") == "PA12-CF");
    CHECK(match(cf_presets, "Snapmaker", "PA12-CF", "CF15", "102030FF") == "PA12-CF10");
}

// Orca: the same for glass fibre. QIDI ships "QIDI PPS-GF" (filament_type PPS-GF), and a GF20
// spool has to reach it as readily as a preset that spells the loading out.
TEST_CASE("A GF sub type matches every GF fibre loading", "[Snapmaker]")
{
    const std::vector<FilamentSpec> gf_presets{
        {"QIDI PPS-GF",   "PPS-GF",   "PPS-GF", "QIDI", "#F0A0B0"},
        {"QIDI PPS-GF20", "PPS-GF20", "PPS-GF", "QIDI", "#102030"},
    };
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF", "102030FF") == "PPS-GF20");
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF", "F0A0B0FF") == "PPS-GF");
    // A tag reporting the loading reaches the plain -GF preset too.
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF20", "F0A0B0FF") == "PPS-GF");
    CHECK(match(gf_presets, "QIDI", "PPS-GF", "GF20", "102030FF") == "PPS-GF20");
}

// Orca: the fibre word still has to end at a digit or a boundary. "CFX" is its own product, so a
// CF spool must not prefer it - here it is an exact colour match and still has to lose.
TEST_CASE("A CF sub type does not match a CFX preset", "[Snapmaker]")
{
    const std::vector<FilamentSpec> cfx_presets{
        {"Snapmaker PA12-CF",  "PA12-CF",  "PA12-CF", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PA12-CFX", "PA12-CFX", "PA12-CF", "Snapmaker", "#102030"},
    };
    CHECK(match(cfx_presets, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-CF");
}

// Orca: combine_filament_type() has already folded CF into filament_type, so a CF spool may still
// take a correctly typed preset whose name does not repeat the fibre - unlike a finish sub type.
TEST_CASE("A CF sub type stays a preference once the type carries the fibre", "[Snapmaker]")
{
    const std::vector<FilamentSpec> unnamed_fibre{
        {"Snapmaker PA12 Structural", "PA12-STRUCT", "PA12-CF", "Snapmaker", "#102030"},
    };
    CHECK(match(unnamed_fibre, "Snapmaker", "PA12-CF", "CF", "102030FF") == "PA12-STRUCT");
}

// Orca: a profile with no declared colour used to score as black, which let it win every dark
// spool and beat profiles that do declare a colour. It is now unranked - a last resort only.
TEST_CASE("A preset with no colour is unranked, not black", "[Snapmaker]")
{
    const std::vector<FilamentSpec> mixed{
        {"Snapmaker PETG Clear", "PETG-CLEAR", "PETG", "Snapmaker", "#FFFFFF"},
        {"Snapmaker PETG",       "PETG-PLAIN", "PETG", "Snapmaker", ""},
    };
    // A dark spool: black would be the closer match, but the colourless preset cannot be ranked.
    CHECK(match(mixed, "Snapmaker", "PETG", "", "292929FF") == "PETG-CLEAR");
    CHECK(match(mixed, "Snapmaker", "PETG", "", "FEFEFEFF") == "PETG-CLEAR");

    // With nothing else to go on it is still returned, rather than reporting no match at all.
    const std::vector<FilamentSpec> colourless{
        {"Snapmaker PETG", "PETG-PLAIN", "PETG", "Snapmaker", ""},
    };
    CHECK(match(colourless, "Snapmaker", "PETG", "", "292929FF") == "PETG-PLAIN");
}

// Orca: Orca ships U1-compatible presets for a handful of vendors, so a spool from any other
// brand finds nothing in the vendor pass. Orca's own Generic presets cover the sub types the U1
// sees and carry no other brand's temperatures or flow, so they are the fallback - ahead of the
// caller's filament_id_by_type(), which ignores the sub type entirely.
TEST_CASE("A spool from an unknown vendor falls back to a Generic preset", "[Snapmaker]")
{
    const std::vector<FilamentSpec> library{
        {"Generic PLA",      "PLA-GENERIC", "PLA", "Generic", "#102030"},
        {"Generic PLA Silk", "PLA-SILK",    "PLA", "Generic", "#F0A0B0"},
    };
    // Nothing carries the spool's vendor, and the plain preset is the exact colour match, so only
    // the sub type can decide it.
    CHECK(match(library, "Polar Filament", "PLA", "Silk", "102030FF") == "PLA-SILK");
    // With no sub type the Generic preset of the type is taken, rather than whichever preset
    // filament_id_by_type() happens to find first.
    CHECK(match(library, "Polar Filament", "PLA", "", "102030FF") == "PLA-GENERIC");
    // Within the sub type, colour still ranks.
    const std::vector<FilamentSpec> two_silks{
        {"Generic PLA",         "PLA-GENERIC", "PLA", "Generic", "#102030"},
        {"Generic PLA Silk",    "PLA-SILK",    "PLA", "Generic", "#F0A0B0"},
        {"Generic PLA Silk HF", "PLA-SILK-HF", "PLA", "Generic", "#102030"},
    };
    CHECK(match(two_silks, "Polar Filament", "PLA", "Silk", "102030FF") == "PLA-SILK-HF");
}

// Orca: the fallback pass looks at Generic presets only. An unknown brand's Matte spool taking
// "Snapmaker PLA Matte", or a user's Matte preset from a third brand, would print with that
// brand's temperatures and flow, which is worse than a plain profile that carries nobody's.
TEST_CASE("The Generic pass ignores other brands' presets", "[Snapmaker]")
{
    const std::vector<FilamentSpec> other_brand{
        {"Generic PLA",         "PLA-GENERIC", "PLA", "Generic",   "#102030"},
        {"Snapmaker PLA Matte", "SM-MATTE",    "PLA", "Snapmaker", "#F0A0B0"},
    };
    // The Snapmaker preset names the sub type and matches the colour exactly, and still loses.
    CHECK(match(other_brand, "Anycubic", "PLA", "Matte", "F0A0B0FF") == "PLA-GENERIC");

    // A Generic preset that does name the finish is taken, however far its colour.
    const std::vector<FilamentSpec> generic_matte{
        {"Generic PLA",       "PLA-GENERIC", "PLA", "Generic", "#102030"},
        {"Generic PLA Matte", "PLA-MATTE",   "PLA", "Generic", "#F0A0B0"},
    };
    CHECK(match(generic_matte, "Anycubic", "PLA", "Matte", "102030FF") == "PLA-MATTE");
}

// Orca: a tag that reports no vendor matches no profile's filament_vendor, so the vendor pass
// finds nothing for it - a vendorless spool must not take the closest-coloured preset of any
// brand. The Generic pass then handles it, with or without a sub type.
TEST_CASE("A tag with no vendor does not match every vendor", "[Snapmaker]")
{
    const std::vector<FilamentSpec> library{
        {"Generic PLA",      "PLA-GENERIC", "PLA", "Generic",   "#102030"},
        {"Snapmaker PLA",    "SM-PLA",      "PLA", "Snapmaker", "#102030"},
        {"Generic PLA Silk", "PLA-SILK",    "PLA", "Generic",   "#F0A0B0"},
    };
    // The Snapmaker preset is an equally exact colour match and is never considered.
    CHECK(match(library, "", "PLA", "", "102030FF") == "PLA-GENERIC");
    // A vendorless tag that does name a sub type still reaches it through the Generic pass.
    CHECK(match(library, "", "PLA", "Silk", "102030FF") == "PLA-SILK");
}

// Orca: the Generic pass only helps for a type Orca ships a Generic preset of. For any other
// type the slot falls through to the caller's type-only lookup, as it did before - an unrelated
// vendor's filament is never dragged in.
TEST_CASE("A type with no Generic preset falls through", "[Snapmaker]")
{
    const std::vector<FilamentSpec> library{
        {"Generic PLA", "PLA-GENERIC", "PLA",    "Generic", "#102030"},
        {"QIDI PPS-GF", "PPS-GF",      "PPS-GF", "QIDI",    "#102030"},
    };
    CHECK(match(library, "Polar Filament", "PPS-GF", "GF", "102030FF").empty());
    // A sub type no preset carries is still only a preference, so the plain Generic preset of the
    // type is taken.
    CHECK(match(library, "Polar Filament", "PLA", "Pure", "102030FF") == "PLA-GENERIC");
}

// Orca: sync_ams_list() resolves a filament_id to the first base preset carrying it, so a derived
// user copy can never be loaded and must not win the match - even with an exact colour.
TEST_CASE("A derived user preset never wins the match", "[Snapmaker]")
{
    const std::vector<FilamentSpec> with_copy{
        {"Snapmaker PLA Basic",      "PLA-BASIC", "PLA", "Snapmaker", "#F0A0B0"},
        {"Snapmaker PLA Basic copy", "PLA-COPY",  "PLA", "Snapmaker", "#102030", "Snapmaker PLA Basic"},
    };
    CHECK(match(with_copy, "Snapmaker", "PLA", "", "102030FF") == "PLA-BASIC");
}

// Orca: only CF and GF are material types; every other sub type is a finish or a brand name, and a
// base that already carries the suffix must not gain a second one.
TEST_CASE("Only CF and GF change the material type", "[Snapmaker]")
{
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "CF") == "PLA-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PETG", "GF") == "PETG-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12-CF", "CF") == "PA12-CF");
    // A fibre loading is not a material type: MaterialType::all() has PA12-CF, never PA12-CF10.
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12", "CF10") == "PA12-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PA12-CF", "CF10") == "PA12-CF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("ABS", "GF30") == "ABS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PPS", "GF20") == "PPS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PPS-GF", "GF20") == "PPS-GF");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "Silk") == "PLA");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("PLA", "NONE") == "PLA");
    CHECK(SnapmakerPrinterAgent::combine_filament_type("", "CF") == "PLA");
}

TEST_CASE("U1 loaded-spool selections reach the native print mapping without changing slice tool IDs", "[Snapmaker][ToolMapping]")
{
    DynamicPrintConfig config;
    config.set_key_value("filament_map", new ConfigOptionInts{1, 2, 3, 4});
    config.set_key_value("filament_device_map", new ConfigOptionInts{0, 3, 0, 0});
    const auto mapping = SnapmakerProtocol::filament_mapping(config);
    CHECK(mapping == "[0,3,0,0]");
    CHECK(SnapmakerProtocol::start_script("sliding capy.gcode", mapping) ==
          "SDCARD_PRINT_FILE_WITH_PARAMETERS FILENAME=\"sliding capy.gcode\" MAP_TABLE=\"[[0,0],[1,2],[2,2],[3,3]]\"");
    CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{1, 2, 3, 4});

    DynamicPrintConfig restored;
    restored.set_deserialize_strict("filament_device_map", config.option("filament_device_map")->serialize());
    CHECK(SnapmakerProtocol::filament_mapping(restored) == mapping);
}

TEST_CASE("U1 jobs without loaded-spool assignments keep their existing start behavior", "[Snapmaker][ToolMapping]")
{
    DynamicPrintConfig config;
    CHECK(SnapmakerProtocol::filament_mapping(config).empty());
    config.set_key_value("filament_device_map", new ConfigOptionInts{0, 0, 0, 0});
    CHECK(SnapmakerProtocol::filament_mapping(config).empty());
}

TEST_CASE("Invalid U1 mappings cannot generate a print start command", "[Snapmaker][ToolMapping]")
{
    for (const auto* mapping : {"", "[]", "[0,5]", "[-1,3]", "[0,2.5]", "[0,\"3\"]", "{}"}) {
        CAPTURE(mapping);
        CHECK(SnapmakerProtocol::start_script("part.gcode", mapping).empty());
    }
    CHECK(SnapmakerProtocol::start_script("part\"\nG28", "[0,3]").empty());
}

TEST_CASE("The final Print-dialog choices map every U1 color without Prepare bindings", "[Snapmaker][ToolMapping][Regression]")
{
    // Black, red and white are project filaments 1..3, loaded in physical heads 3, 4 and 2.
    // The remaining project filaments do not print; their holes must not compact the indices.
    const auto mapping = SnapmakerProtocol::device_mapping_from_trays("[2,3,1,-1,-1]");
    REQUIRE(mapping.has_value());
    CHECK(*mapping == "[3,4,2,0,0]");
    CHECK(SnapmakerProtocol::start_script("frame.gcode", *mapping) ==
          "SDCARD_PRINT_FILE_WITH_PARAMETERS FILENAME=\"frame.gcode\" MAP_TABLE=\"[[0,2],[1,3],[2,1],[3,3]]\"");
}

TEST_CASE("U1 dialog mappings preserve the first head and sparse logical filament indices", "[Snapmaker][ToolMapping]")
{
    const auto mapping = SnapmakerProtocol::device_mapping_from_trays("[0,-1,-1,-1,-1,3]");
    REQUIRE(mapping.has_value());
    CHECK(*mapping == "[1,0,0,0,0,4]");
    CHECK(SnapmakerProtocol::start_script("frame.gcode", *mapping) ==
          "SDCARD_PRINT_FILE_WITH_PARAMETERS FILENAME=\"frame.gcode\" MAP_TABLE=\"[[0,0],[1,1],[2,2],[3,3],[5,3]]\"");
    CHECK(SnapmakerProtocol::device_mapping_from_trays("[3,2,1,0]") == std::optional<std::string>{"[4,3,2,1]"});
}

TEST_CASE("Invalid U1 dialog mappings cannot silently fall back to filament order", "[Snapmaker][ToolMapping]")
{
    const std::string mapping = GENERATE(as<std::string>{}, "", "[]", "[-1,-1]", "[4]", "[-2,0]", "[0,1.5]", "[true]",
                                         "[\"2\"]", "{}", "[0,", "[18446744073709551615]", "[0,18446744073709551615]");
    CAPTURE(mapping);
    CHECK_FALSE(SnapmakerProtocol::device_mapping_from_trays(mapping).has_value());
}

TEST_CASE("U1 dialog mappings respect the firmware's logical filament limit", "[Snapmaker][ToolMapping]")
{
    auto choices = nlohmann::json::array();
    for (int i = 0; i < 31; ++i)
        choices.push_back(-1);
    choices.push_back(2);
    const auto mapping = SnapmakerProtocol::device_mapping_from_trays(choices.dump());
    REQUIRE(mapping.has_value());
    CHECK(SnapmakerProtocol::start_script("frame.gcode", *mapping) ==
          "SDCARD_PRINT_FILE_WITH_PARAMETERS FILENAME=\"frame.gcode\" MAP_TABLE=\"[[0,0],[1,1],[2,2],[3,3],[31,2]]\"");
    choices.push_back(0);
    CHECK_FALSE(SnapmakerProtocol::device_mapping_from_trays(choices.dump()).has_value());
}

TEST_CASE("A project snapshot cannot replace an installed loaded-spool profile", "[Snapmaker][Regression]")
{
    FilamentTestCollection filaments;
    populate(filaments, {
        {"Snapmaker PLA Matte", "MATTE-INSTALLED", "PLA", "Snapmaker", "#FFFFFF"},
        {"(frame.3mf)", "MATTE-PROJECT", "PLA", "Snapmaker", "#485155"},
    });
    auto* snapshot = filaments.find_preset("(frame.3mf)");
    REQUIRE(snapshot != nullptr);
    const bool external = GENERATE(false, true);
    snapshot->is_system = false;
    snapshot->is_external = external;
    snapshot->is_project_embedded = !external;
    CHECK(SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(
        filaments, "Snapmaker", "PLA", "Matte", "485155FF") == "MATTE-INSTALLED");
}

TEST_CASE("A project snapshot alone does not identify a loaded spool", "[Snapmaker][Regression]")
{
    FilamentTestCollection filaments;
    populate(filaments, {{"(frame.3mf)", "MATTE-PROJECT", "PLA", "Snapmaker", "#485155"}});
    auto* snapshot = filaments.find_preset("(frame.3mf)");
    REQUIRE(snapshot != nullptr);
    snapshot->is_system = false;
    snapshot->is_external = true;
    snapshot->is_project_embedded = true;
    CHECK(SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(
        filaments, "Snapmaker", "PLA", "Matte", "485155FF").empty());
}

TEST_CASE("An installed standalone user profile remains eligible for a loaded spool", "[Snapmaker][Regression]")
{
    FilamentTestCollection filaments;
    populate(filaments, {{"My Snapmaker PLA", "USER-PLA", "PLA", "Snapmaker", "#485155"}});
    auto* preset = filaments.find_preset("My Snapmaker PLA");
    REQUIRE(preset != nullptr);
    preset->is_system = false;
    CHECK(SnapmakerPrinterAgent::find_closest_color_preset_by_vendor_and_type(
        filaments, "Snapmaker", "PLA", "", "485155FF") == "USER-PLA");
}
