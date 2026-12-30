#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/Utils/FibreSeekPrinterAgent.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace Slic3r;
using json = nlohmann::json;

namespace {

struct FilamentSpec
{
    const char* name;
    const char* filament_id;
    const char* filament_type;
    int         nozzle_temperature;
};

// A standalone collection of compatible system base filament presets
struct FilamentPresets : public PresetCollection
{
    explicit FilamentPresets(const std::vector<FilamentSpec>& specs)
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
    {
        for (const FilamentSpec& spec : specs) {
            DynamicPrintConfig config(default_preset().config);
            config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
            config.set_key_value("nozzle_temperature", new ConfigOptionInts{spec.nozzle_temperature});
            load_preset(std::string(), spec.name, config, /*select=*/false);
        }
        // A second pass, as load_preset() keeps the presets sorted and moves earlier ones
        for (const FilamentSpec& spec : specs) {
            Preset* preset        = find_preset(spec.name);
            preset->filament_id   = spec.filament_id;
            preset->is_system     = true;
            preset->is_default    = false;
            preset->is_visible    = true;
            preset->is_compatible = true;
        }
    }
};

const std::vector<FilamentSpec> PRESETS = {
    {"CFC ASA @Printer", "CFC-ASA", "ASA", 270},       {"CFC PETG @Printer", "CFC-PETG", "PETG", 270},
    {"ASA Plastic @Printer", "ASA", "ASA", 270},       {"PETG Plastic @Printer", "PETG", "PETG", 240},
    {"PLA Plastic @Printer", "PLA", "PLA", 220},       {"PLA HT Plastic @Printer", "PLA-HT", "PLA", 210},
    {"PET-CF Plastic @Printer", "PET-CF", "PET-CF", 310},
};

const json MATERIALS = json::parse(R"({"materials": {
    "M_ASA":  {"name": "ASA",     "polymer_type": "ASA",    "extrusion_temp": 270},
    "M_PETG": {"name": "PETG",    "polymer_type": "PETG",   "extrusion_temp": 250},
    "M_HT":   {"name": "PLA HT",  "polymer_type": "PLA",    "extrusion_temp": 210},
    "M_PCF":  {"name": "PET CF",  "polymer_type": "PET_CF", "extrusion_temp": 310},
    "M_TPU":  {"name": "Rubbery", "polymer_type": "TPU",    "extrusion_temp": 220},
    "M_F":    {"name": "Fiber A", "polymer_type": "CCF",    "extrusion_temp": 240}
}})");

json spools(const std::string& p1, const std::string& p2, const std::string& fiber)
{
    return {{"spools",
             {{"P1", {{"material_id", p1}, {"color", "#112233"}}},
              {"P2", {{"material_id", p2}, {"color", "#445566"}}},
              {"F", {{"material_id", fiber}, {"color", "#000000"}}}}}};
}

using Trays = std::vector<FibreSeekPrinterAgent::AmsTrayData>;

} // namespace

TEST_CASE("The composite spool takes a CFC preset and the plastic spool a plastic one", "[FibreSeekPrinterAgent]")
{
    const FilamentPresets filaments(PRESETS);
    Trays                 trays;
    std::string           note;
    REQUIRE(FibreSeekPrinterAgent::parse_spools(spools("M_ASA", "M_ASA", "M_F"), MATERIALS, &filaments, trays, note));

    REQUIRE(trays.size() == 2);
    CHECK(trays[0].slot_index == 0);
    CHECK(trays[0].has_filament);
    CHECK(trays[0].tray_info_idx == "CFC-ASA");
    CHECK(trays[0].tray_type == "ASA");
    CHECK(trays[0].tray_color == "#112233");
    CHECK(trays[0].nozzle_temp == 270);
    CHECK(trays[1].slot_index == 1);
    CHECK(trays[1].tray_info_idx == "ASA");
    CHECK(trays[1].tray_color == "#445566");
    // The fiber is no filament of the project: it is only named
    CHECK(note.find("Fiber A") != std::string::npos);
}

TEST_CASE("Materials of one type are told apart by name, then by nozzle temperature", "[FibreSeekPrinterAgent]")
{
    const FilamentPresets filaments(PRESETS);
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, false, "PLA HT", "PLA", 230) == "PLA-HT");
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, false, "PET CF", "PET_CF", 310) == "PET-CF");
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, false, "Brand X", "PLA", 218) == "PLA");
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, false, "Brand X", "PLA", 211) == "PLA-HT");
    // A type of its own is never replaced with the plain material
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, false, "PLA CF", "PLA_CF", 210).empty());
}

TEST_CASE("A preset the selected printer cannot use is not picked", "[FibreSeekPrinterAgent]")
{
    FilamentPresets filaments(PRESETS);
    filaments.find_preset("CFC ASA @Printer")->is_compatible = false;
    CHECK(FibreSeekPrinterAgent::find_filament_id(filaments, true, "ASA", "ASA", 270).empty());
}

TEST_CASE("A material without a preset for its head leaves the slot without one and says so", "[FibreSeekPrinterAgent]")
{
    const FilamentPresets filaments(PRESETS);
    Trays                 trays;
    std::string           note;
    REQUIRE(FibreSeekPrinterAgent::parse_spools(spools("M_TPU", "M_PETG", "M_F"), MATERIALS, &filaments, trays, note));
    CHECK(trays[0].has_filament);
    CHECK(trays[0].tray_info_idx.empty());
    CHECK(note.find("Rubbery") != std::string::npos);
    CHECK(trays[1].tray_info_idx == "PETG");
}

TEST_CASE("Empty spools stay empty slots, so the plastic head is still filament 2", "[FibreSeekPrinterAgent]")
{
    const FilamentPresets filaments(PRESETS);
    Trays                 trays;
    std::string           note;
    REQUIRE(FibreSeekPrinterAgent::parse_spools(spools("", "M_PETG", ""), MATERIALS, &filaments, trays, note));
    REQUIRE(trays.size() == 2);
    CHECK_FALSE(trays[0].has_filament);
    CHECK(trays[1].slot_index == 1);
    CHECK(trays[1].tray_info_idx == "PETG");
    CHECK_FALSE(note.empty());
}

TEST_CASE("Spool files of an unexpected shape do not throw", "[FibreSeekPrinterAgent]")
{
    const FilamentPresets filaments(PRESETS);
    Trays                 trays;
    std::string           note;
    for (const char* text : {"null", "[]", "{}", "{\"spools\": 3}", "{\"spools\": {\"F\": {}}}", "{\"spools\": {\"P1\": null}}"}) {
        CAPTURE(text);
        CHECK_FALSE(FibreSeekPrinterAgent::parse_spools(json::parse(text), MATERIALS, &filaments, trays, note));
        CHECK(trays.empty());
    }
    // A material the list does not hold, and members of the wrong type
    REQUIRE(FibreSeekPrinterAgent::parse_spools(json::parse(R"({"spools": {"P1": {"material_id": "GONE", "color": 7}, "P2": {"material_id": 5}}})"),
                                                MATERIALS, &filaments, trays, note));
    CHECK(trays[0].has_filament);
    CHECK(trays[0].tray_info_idx.empty());
    CHECK_FALSE(trays[1].has_filament);
    CHECK(note.find("GONE") != std::string::npos);
    REQUIRE(FibreSeekPrinterAgent::parse_spools(spools("M_ASA", "M_ASA", "M_F"), json(), &filaments, trays, note));
    CHECK(trays[0].tray_info_idx.empty());
}
