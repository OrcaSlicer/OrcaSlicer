#include "PrintDeliveryValidation.hpp"
#include "Config.hpp"
#include "LocalesUtils.hpp"
#include "PlatePrintSetup.hpp"
#include "PrintConfig.hpp"
#include "PrinterFamily.hpp"
#include "libslic3r.h"

#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <ios>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {

std::string string_option(const DynamicPrintConfig& config, const char* key)
{
    const auto* option = config.option<ConfigOptionString>(key);
    return option ? option->value : std::string();
}

bool has_host(const DynamicPrintConfig& config, PrintHostType type)
{
    // Loaded presets store enums generically; both forms report the value.
    const ConfigOption* host = config.option("host_type");
    return host && host->getInt() == int(type);
}

PrintDeliveryIdentity delivery_identity(const DynamicPrintConfig& config)
{
    return {string_option(config, "printer_model"), string_option(config, "printer_variant"),
            string_option(config, "printer_settings_id")};
}

std::string value_after(const std::string& line, const std::string& key)
{
    const std::string prefix = "; " + key + " = ";
    return line.compare(0, prefix.size(), prefix) == 0 ? line.substr(prefix.size()) : std::string();
}

bool same_setup(const PrintDeliveryIdentity& a, const PrintDeliveryIdentity& b)
{
    return a.model == b.model && a.nozzle == b.nozzle;
}

bool parse_nozzle(std::string_view text, double& value)
{
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    size_t parsed = 0;
    value = string_to_double_decimal_point(text, &parsed);
    return !text.empty() && parsed == text.size() && std::isfinite(value) && value > 0.;
}

// A profile names one nozzle variant ("0.4"); a G-code footer lists every
// extruder's nozzle ("0.4,0.4"). Each listed nozzle must match the variant.
bool same_sliced_nozzle(const std::string& variant, const std::string& sliced)
{
    if (variant.empty() || sliced.empty()) return false;
    if (variant == sliced) return true;
    double expected = 0.;
    if (!parse_nozzle(variant, expected)) return false;
    std::string_view rest(sliced);
    for (;;) {
        const size_t comma = rest.find(',');
        double value = 0.;
        if (!parse_nozzle(rest.substr(0, comma), value) || std::abs(value - expected) > 1e-6) return false;
        if (comma == std::string_view::npos) return true;
        rest.remove_prefix(comma + 1);
    }
}

// Reads the settings footer of the actual G-code selected for delivery.
PrintDeliveryIdentity read_gcode_delivery_identity(const std::string& path)
{
    // UTF-8 paths, including non-ASCII Windows paths, need the nowide stream.
    boost::nowide::ifstream input(path.c_str(), std::ios::binary | std::ios::ate);
    if (!input) return {};
    const auto size = input.tellg();
    if (size <= 0) return {};
    constexpr std::streamoff footer_limit = 1024 * 1024;
    const std::streamoff start = std::max<std::streamoff>(0, std::streamoff(size) - footer_limit);
    input.seekg(start);
    std::string line;
    if (start > 0) std::getline(input, line); // Discard a partial line.
    PrintDeliveryIdentity identity;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (auto value = value_after(line, "printer_model"); !value.empty()) identity.model = std::move(value);
        if (auto value = value_after(line, "nozzle_diameter"); !value.empty()) identity.nozzle = std::move(value);
        if (auto value = value_after(line, "printer_settings_id"); !value.empty()) identity.preset = std::move(value);
    }
    return identity;
}

// The model a saved printer is saved as. A family whose model comes from the
// profile choice records it with the printer; any other is known by its profile.
std::string destination_model(const PrinterFamily& family, const std::string& physical_model,
                              const PrintDeliveryIdentity& profile)
{
    return family.model_from_profile ? physical_model : profile.model;
}

// Whether the saved printer names one known model and nozzle. An unknown model
// is never guessed: the user confirms it by choosing the printer's profile.
PrintDeliveryIssue check_destination(const PrinterFamily& family, const std::string& physical_model,
                                     const PrintDeliveryIdentity& profile)
{
    const auto model = destination_model(family, physical_model, profile);
    // Discovery can report only the brand until the user confirms the model.
    if (model.empty() || (family.unconfirmed_model && model == family.unconfirmed_model))
        return PrintDeliveryIssue::unknown_destination_model;
    if (model != profile.model || profile.nozzle.empty())
        return PrintDeliveryIssue::destination_profile_mismatch;
    return PrintDeliveryIssue::none;
}

// A saved printer accepts a plate whose printer, and the editing printer that
// uploads it, use the model and nozzle of the printer's saved profile.
PrintDeliveryIssue check_saved_delivery(const PrinterFamily& family, const std::string& physical_model,
    const PrintDeliveryIdentity& saved_profile,
    const PrintDeliveryIdentity& plate_setup,
    const PrintDeliveryIdentity& editing_setup)
{
    if (const auto issue = check_destination(family, physical_model, saved_profile); issue != PrintDeliveryIssue::none)
        return issue;
    if (!same_setup(saved_profile, plate_setup))
        return PrintDeliveryIssue::plate_profile_mismatch;
    if (!same_setup(plate_setup, editing_setup))
        return PrintDeliveryIssue::editing_profile_mismatch;
    return PrintDeliveryIssue::none;
}

// A single-nozzle Flashforge upload also needs already-generated G-code that
// was sliced for the plate's setup.
PrintDeliveryIssue check_flashforge_slice(const PrintDeliveryIdentity& plate_setup,
    const PrintDeliveryIdentity& sliced_gcode,
    bool slice_ready)
{
    if (!slice_ready) return PrintDeliveryIssue::slice_not_ready;
    if (sliced_gcode.model.empty() || sliced_gcode.nozzle.empty())
        return PrintDeliveryIssue::slice_identity_unavailable;
    if (plate_setup.model != sliced_gcode.model || !same_sliced_nozzle(plate_setup.nozzle, sliced_gcode.nozzle) ||
        (!plate_setup.preset.empty() && !sliced_gcode.preset.empty() && plate_setup.preset != sliced_gcode.preset))
        return PrintDeliveryIssue::slice_profile_mismatch;
    return PrintDeliveryIssue::none;
}

// The one used-filament rule for every destination. GCodeProcessor keys
// total_volumes_per_extruder by logical filament (despite its name) and adds an
// entry only when a model, support, wipe-tower or flush move contributes a
// non-zero volume; ordinary G-code contributes only positive volumes. A listed
// filament is therefore a used one. A listed total that is not positive and
// finite (only malformed custom G-code, such as a negative purge length, yields
// one) contradicts that, so the used set is unknown rather than guessed from
// the remaining entries. A slice that is not ready for print has no used set.
bool used_filaments_known(const PrintDeliveryPlate& plate)
{
    return plate.ready_for_print && std::all_of(plate.volumes.begin(), plate.volumes.end(),
        [](const auto& used) { return std::isfinite(used.second) && used.second > 0.; });
}

const char* nozzle_volume_name(int type)
{
    return type == nvtStandard ? "standard" : type == nvtHighFlow ? "high_flow" : "";
}

// The slice-time settings of each used filament, taken from the plate's own Print.
std::vector<SnapmakerPrintFilament> snapmaker_filaments(const PrintDeliveryPlate& plate)
{
    const auto& config = *plate.sliced_config;
    const auto* types = config.option<ConfigOptionStrings>("filament_type");
    const auto* colors = config.option<ConfigOptionStrings>("filament_colour");
    const auto* diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    const auto* temperatures = config.option<ConfigOptionInts>("nozzle_temperature");
    const auto* filament_diameters = config.option<ConfigOptionFloats>("filament_diameter");
    const auto* ratios = config.option<ConfigOptionFloats>("filament_flow_ratio");
    const auto* speeds = config.option<ConfigOptionFloats>("filament_max_volumetric_speed");
    const auto* nozzle_volumes = config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    std::vector<SnapmakerPrintFilament> filaments;
    for (const auto& [id, volume] : plate.volumes) {
        SnapmakerPrintFilament f;
        f.id = int(id);
        // As Print::get_extruder_id: an unmapped filament prints with the first extruder.
        f.default_toolhead = id < plate.filament_map.size() ? plate.filament_map[id] - 1 : 0;
        const bool known_toolhead = f.default_toolhead >= 0;
        if (types && !types->values.empty()) f.type = types->get_at(id);
        if (colors && !colors->values.empty()) f.color = colors->get_at(id);
        if (diameters && known_toolhead && size_t(f.default_toolhead) < diameters->values.size())
            f.nozzle_diameter = diameters->values[f.default_toolhead];
        if (temperatures && !temperatures->values.empty()) f.temperature = temperatures->get_at(id);
        if (ratios && !ratios->values.empty()) f.flow_ratio = ratios->get_at(id);
        if (speeds && !speeds->values.empty()) f.max_volumetric_speed = speeds->get_at(id);
        if (id < plate.filament_volume_map.size())
            f.volume_type = nozzle_volume_name(plate.filament_volume_map[id]);
        else if (nozzle_volumes && known_toolhead && size_t(f.default_toolhead) < nozzle_volumes->values.size())
            f.volume_type = nozzle_volume_name(nozzle_volumes->values[f.default_toolhead]);
        if (filament_diameters && !filament_diameters->values.empty()) {
            const double diameter = filament_diameters->get_at(id);
            if (diameter > 0.) f.used_mm = volume / (PI * diameter * diameter * 0.25);
        }
        filaments.push_back(std::move(f));
    }
    return filaments;
}

} // namespace

bool is_snapmaker_u1_printer(const DynamicPrintConfig& config)
{
    return string_option(config, "printer_model") == "Snapmaker U1" && has_host(config, htMoonraker);
}

bool same_printer_setup(const DynamicPrintConfig& a, const DynamicPrintConfig& b)
{
    return same_setup(delivery_identity(a), delivery_identity(b));
}

bool flashforge_destination_confirmed(const std::string& physical_model, const DynamicPrintConfig& profile)
{
    return check_destination(printer_family("flashforge"), physical_model, delivery_identity(profile)) == PrintDeliveryIssue::none;
}

PrintDeliveryPreflight preflight_print_delivery(const DynamicPrintConfig& printer, const PrintDeliveryPlate& plate,
                                                const SavedPrinterDestination* saved)
{
    PrintDeliveryPreflight result;
    const auto refuse = [&result](PrintDeliveryIssue issue) {
        result.issue = issue;
        return result;
    };
    // Saved-printer checks apply to plates sent to a saved printer. A plate
    // without one keeps Orca's physical-printer upload through the preset's host;
    // a Flashforge upload is only ever to a saved Flashforge.
    const bool flashforge_host = has_host(printer, htFlashforge);
    if (!plate.setup.destination.empty() && (flashforge_host || saved)) {
        if (!saved) return refuse(PrintDeliveryIssue::destination_not_connected);
        const auto& family = printer_family(saved->family);
        if (!saved->connection_matches || !has_host(printer, family.host_type))
            return refuse(PrintDeliveryIssue::destination_not_connected);
        if (!saved->profile) return refuse(PrintDeliveryIssue::destination_setup_unavailable);
        const auto profile = delivery_identity(*saved->profile);
        result.destination_identity = {destination_model(family, saved->physical_model, profile), profile.nozzle, profile.preset};
        // A plate without its own setup is sliced from the editing context.
        result.plate_identity = delivery_identity(plate.setup.empty() ? printer : plate.setup.config);
        auto issue = check_saved_delivery(family, saved->physical_model, profile, result.plate_identity, delivery_identity(printer));
        if (issue == PrintDeliveryIssue::none && flashforge_host) {
            if (plate.ready_for_print) result.sliced_identity = read_gcode_delivery_identity(plate.gcode_path);
            issue = check_flashforge_slice(result.plate_identity, result.sliced_identity, plate.ready_for_print);
        }
        if (issue != PrintDeliveryIssue::none) return refuse(issue);
    }

    const bool known = used_filaments_known(plate);
    result.used_filaments = known ? int(plate.volumes.size()) : 0;
    if (!is_snapmaker_u1_printer(printer)) return result;
    // The U1 task describes one plate's G-code, exported from the selected plate.
    if (plate.scope == PrintDeliveryScope::other_plate) return refuse(PrintDeliveryIssue::u1_plate_not_selected);
    if (plate.scope == PrintDeliveryScope::all_plates || !known || !plate.sliced_config)
        return refuse(PrintDeliveryIssue::u1_slice_unavailable);
    if (plate.volumes.size() > 4) return refuse(PrintDeliveryIssue::u1_too_many_filaments);
    result.u1_filaments = snapmaker_filaments(plate);
    return result;
}

} // namespace Slic3r
