#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProfileLibrary.hpp"
#include "libslic3r/Semver.hpp"

using namespace Slic3r;

namespace {

Preset &add_inmemory_preset(PresetCollection &coll, const std::string &name)
{
    DynamicPrintConfig config(coll.default_preset().config);
    config.option<ConfigOptionString>(BBL_JSON_KEY_INHERITS, true)->value = std::string();
    return coll.load_preset(std::string(), name, config, /*select=*/false);
}

VendorProfile::PrinterModel printer_model(const std::string &name, const std::string &model_id, const std::vector<std::string> &nozzles)
{
    VendorProfile::PrinterModel model;
    model.id       = name;
    model.name     = name;
    model.model_id = model_id;
    for (const std::string &nozzle : nozzles)
        model.variants.emplace_back(nozzle);
    return model;
}

// One vendor bundle with two printer models, and the filaments a machine facing dialog chooses from:
// - Printer A has a 0.4 and a 0.6 nozzle preset. Printer B has two presets on its one 0.4 nozzle,
//   which accept different filaments. Printer C names no printer_variant, so the export skips it.
// - Generic ABS and Generic PETG are Orca Filament Library generics. The vendor's tuned Generic ABS
//   shadows the library one on Printer A 0.4 and keeps its id; the vendor PETG that shadows Generic
//   PETG on Printer A 0.6 has an id of its own.
// - Acme CF fits only Printer A 0.6, and Acme PLA only the first Printer B preset.
// - Nozzle temperature ranges: the two Generic ABS presets give different ones, Acme CF a usable
//   one, and the others one a printer could not use (a zero, a minimum above the maximum, a
//   missing end).
struct LibraryBundle
{
    PresetBundle  bundle;
    VendorProfile library{PresetBundle::ORCA_FILAMENT_LIBRARY};
    VendorProfile acme{"ACME"};

    LibraryBundle()
    {
        // VendorProfile's constructor takes an id; the library rule and the model's vendor use the name.
        library.name = PresetBundle::ORCA_FILAMENT_LIBRARY;
        acme.name    = "Acme Printers";
        acme.models  = {printer_model("Printer A", "acme-printer-a", {"0.4", "0.6"}),
                        printer_model("Printer B", "acme-printer-b", {"0.4"})};
        acme.config_version = Semver(1, 2, 3);
        bundle.vendors.emplace("ACME", acme);

        add_printer("Printer A 0.4 nozzle", "Printer A", "0.4");
        add_printer("Printer A 0.6 nozzle", "Printer A", "0.6");
        add_printer("Printer B 0.4 nozzle", "Printer B", "0.4");
        add_printer("Printer B 0.4 nozzle mirror", "Printer B", "0.4");
        add_printer("Printer C", "Printer C", "");

        add_filament(library, "Generic ABS @System", "Generic ABS", "OFgenABS", "ABS", {});
        add_filament(acme, "Generic ABS @Printer A 0.4", "Generic ABS", "OFgenABS", "ABS", {"Printer A 0.4 nozzle"});
        add_filament(library, "Generic PETG @System", "Generic PETG", "OFgenPET", "PETG", {});
        add_filament(acme, "Generic PETG @Printer A 0.6", "Generic PETG", "OFacmPET", "PETG", {"Printer A 0.6 nozzle"});
        add_filament(acme, "Acme CF @Printer A 0.6", "Acme CF", "OFacmeCF", "PLA-CF", {"Printer A 0.6 nozzle"});
        add_filament(acme, "Acme PLA @Printer B", "Acme PLA", "OFacmPLA", "PLA", {"Printer B 0.4 nozzle"});

        nozzle_range("Generic ABS @System", 240, 270);
        nozzle_range("Generic ABS @Printer A 0.4", 250, 280);
        nozzle_range("Acme CF @Printer A 0.6", 220, 260);
        nozzle_range("Acme PLA @Printer B", 0, 230);
        nozzle_range("Generic PETG @System", 250, 230);
        filament("Generic PETG @Printer A 0.6").config.erase("nozzle_temperature_range_high");

        // update_library_profile_excluded_from() derives these from the same alias vendor filaments,
        // and has its own test; it is protected, so record what it would.
        shadow("Generic ABS @System", "Printer A 0.4 nozzle");
        shadow("Generic PETG @System", "Printer A 0.6 nozzle");
    }

    void add_printer(const std::string &name, const std::string &model, const std::string &nozzle)
    {
        Preset &printer   = add_inmemory_preset(bundle.printers, name);
        printer.is_system = true;
        printer.vendor    = &acme;
        printer.config.option<ConfigOptionString>("printer_model", true)->value = model;
        if (!nozzle.empty())
            printer.config.option<ConfigOptionString>("printer_variant", true)->value = nozzle;
    }

    void add_filament(const VendorProfile &owner, const std::string &name, const std::string &alias, const std::string &filament_id,
                      const std::string &type, std::vector<std::string> compatible_printers)
    {
        Preset &preset     = add_inmemory_preset(bundle.filaments, name);
        preset.is_system   = true;
        preset.alias       = alias;
        preset.vendor      = &owner;
        preset.filament_id = filament_id;
        preset.config.option<ConfigOptionStrings>("filament_vendor", true)->values     = {&owner == &library ? "Generic" : "Acme"};
        preset.config.option<ConfigOptionStrings>("filament_type", true)->values       = {type};
        preset.config.option<ConfigOptionStrings>("compatible_printers", true)->values = std::move(compatible_printers);
    }

    Preset &filament(const std::string &name)
    {
        Preset *preset = bundle.filaments.find_preset(name, /*first_visible_if_not_found=*/false, /*real=*/true);
        REQUIRE(preset != nullptr);
        return *preset;
    }

    void shadow(const std::string &name, const std::string &printer) { filament(name).m_excluded_from.insert(printer); }

    void nozzle_range(const std::string &name, int low, int high)
    {
        Preset &preset = filament(name);
        preset.config.option<ConfigOptionInts>("nozzle_temperature_range_low", true)->values  = {low};
        preset.config.option<ConfigOptionInts>("nozzle_temperature_range_high", true)->values = {high};
    }

    const Preset &printer(const std::string &name)
    {
        const Preset *preset = bundle.printers.find_preset(name, /*first_visible_if_not_found=*/false, /*real=*/true);
        REQUIRE(preset != nullptr);
        return *preset;
    }

    std::set<std::string> ids_for_printer(const std::string &name)
    {
        std::set<std::string> ids;
        for (const Preset *filament : bundle.get_filament_presets_for_printer(printer(name), false))
            ids.insert(filament->filament_id);
        return ids;
    }

    std::set<std::string> names_for_printer(const std::string &name)
    {
        std::set<std::string> names;
        for (const Preset *filament : bundle.get_filament_presets_for_printer(printer(name), false))
            names.insert(filament->name);
        return names;
    }
};

std::set<std::string> exported_ids(const nlohmann::json &raw, const std::string &preset)
{
    for (const nlohmann::json &printer : raw.at("printers"))
        if (printer.at("preset") == preset)
            return printer.at("filaments").get<std::set<std::string>>();
    FAIL("no exported printer " << preset);
    return {};
}

} // namespace

TEST_CASE("The profile library export records the dialog's filaments for every printer preset", "[ProfileLibrary]")
{
    LibraryBundle        f;
    const nlohmann::json raw = collect_profile_library(f.bundle);

    SECTION("every system printer preset with a model and nozzle is exported, with the dialog's filaments") {
        std::set<std::string> exported;
        for (const nlohmann::json &printer : raw.at("printers")) {
            const std::string name = printer.at("preset");
            exported.insert(name);
            CHECK(printer.at("filaments").get<std::set<std::string>>() == f.ids_for_printer(name));
        }
        CHECK(exported == std::set<std::string>{"Printer A 0.4 nozzle", "Printer A 0.6 nozzle", "Printer B 0.4 nozzle",
                                                "Printer B 0.4 nozzle mirror"});
    }

    SECTION("the machine lookup the dialog calls gives the same filaments as before") {
        for (const char *nozzle : {"0.4", "0.6"}) {
            std::set<std::string> ids;
            for (const Preset *filament : f.bundle.get_filament_presets_for_machine("Printer A", nozzle, false))
                ids.insert(filament->filament_id);
            CHECK(ids == exported_ids(raw, std::string("Printer A ") + nozzle + " nozzle"));
        }
    }

    SECTION("a shadowed generic is left out, and a vendor tuned generic keeps its id") {
        const std::set<std::string> offered = f.names_for_printer("Printer A 0.4 nozzle");
        CHECK(offered.count("Generic ABS @Printer A 0.4") == 1);
        CHECK(offered.count("Generic ABS @System") == 0);
        CHECK(exported_ids(raw, "Printer A 0.4 nozzle").count("OFgenABS") == 1);
        // Where the shadowing preset has an id of its own, the generic's id is gone from that printer.
        const std::set<std::string> a06 = exported_ids(raw, "Printer A 0.6 nozzle");
        CHECK(a06.count("OFgenPET") == 0);
        CHECK(a06.count("OFacmPET") == 1);
        CHECK(a06.count("OFacmeCF") == 1);
    }

    SECTION("two presets on one model and nozzle are both recorded, each with its own filaments") {
        CHECK(exported_ids(raw, "Printer B 0.4 nozzle").count("OFacmPLA") == 1);
        CHECK(exported_ids(raw, "Printer B 0.4 nozzle mirror").count("OFacmPLA") == 0);
    }

    SECTION("the generics that name no printer are listed once") {
        CHECK(raw.at("universal_filaments").get<std::set<std::string>>() == std::set<std::string>{"OFgenABS", "OFgenPET"});
    }

    SECTION("a model carries its bundle's display name, its model_id and the nozzles its presets have") {
        const nlohmann::json &models = raw.at("models");
        CHECK(models.size() == 2);
        CHECK(models.at("Printer A").at("vendor") == "Acme Printers");
        CHECK(models.at("Printer A").at("model_id") == "acme-printer-a");
        CHECK(models.at("Printer A").at("nozzles") == nlohmann::json({"0.4", "0.6"}));
        CHECK(models.at("Printer B").at("nozzles") == nlohmann::json({"0.4"}));
        CHECK_FALSE(models.contains("Printer C"));
    }

    SECTION("products and bundles are named") {
        CHECK(raw.at("filaments").at("OFacmeCF") == nlohmann::json({{"vendor", "Acme"},
                                                                    {"name", "Acme CF"},
                                                                    {"type", "PLA-CF"},
                                                                    {"nozzle_temp_min", 220},
                                                                    {"nozzle_temp_max", 260}}));
        CHECK(raw.at("filaments").at("OFgenPET").at("name") == "Generic PETG");
        CHECK(raw.at("bundles").at("ACME") == Semver(1, 2, 3).to_string());
    }

    SECTION("a library product takes its range from the library preset that names no printer") {
        // Both Generic ABS presets carry OFgenABS. The vendor's sorts first in the filament list and
        // names the product, but the range is the library preset's.
        const nlohmann::json &generic_abs = raw.at("filaments").at("OFgenABS");
        CHECK(generic_abs.at("vendor") == "Acme");
        CHECK(generic_abs.at("nozzle_temp_min") == 240);
        CHECK(generic_abs.at("nozzle_temp_max") == 270);
    }

    SECTION("a range a printer could not use is left out") {
        // A zero end (Acme PLA), a minimum above the maximum (Generic PETG) and a missing end (the
        // vendor PETG).
        for (const char *id : {"OFacmPLA", "OFgenPET", "OFacmPET"}) {
            INFO(id);
            const nlohmann::json &product = raw.at("filaments").at(id);
            CHECK_FALSE(product.contains("nozzle_temp_min"));
            CHECK_FALSE(product.contains("nozzle_temp_max"));
            CHECK(product.contains("name"));
        }
    }
}
