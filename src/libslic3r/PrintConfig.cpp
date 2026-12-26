#include "PrintConfig.hpp"
#include "Utils.hpp"
#include <boost/filesystem/path.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include "Exception.hpp"
#include "NozzleInventory.hpp"
#include <exception>
#include "CommonDefs.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "PrintConfigConstants.hpp"
#include "BeltTransform.hpp"
#include "ClipperUtils.hpp"
#include "Config.hpp"
#include "Geometry.hpp"
#include "FilamentMixer.hpp"
#include "MachineTopology.hpp"
#include "MaterialType.hpp"
#include "I18N.hpp"
#include "LocalesUtils.hpp"
#include "format.hpp"

#include "GCode/Thumbnails.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <iterator>
#include "enum_bitmask.hpp"
#include <numeric>
#include <cstddef>
#include <cassert>
#include <map>
#include <boost/algorithm/string/classification.hpp>
#include <cstdlib>
#include "libslic3r.h"
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/constants.hpp>
#include <limits>
#include <memory>
#include <boost/preprocessor/cat.hpp>
#include <boost/preprocessor/seq/for_each.hpp>
#include <boost/preprocessor/tuple/to_seq.hpp>
#include <cstdint>
#include <set>
#include <array>
#include <optional>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/format.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/log/trivial.hpp>
#include <boost/thread.hpp>
#include <float.h>
#include <exception>
#include <string>
#include <vector>
#include <utility>
#include <sstream>
#include <unordered_map>

namespace {
std::set<std::string> SplitStringAndRemoveDuplicateElement(const std::string &str, const std::string &separator)
{
    std::set<std::string> result;
    if (str.empty()) return result;

    std::string strs = str + separator;
    size_t      pos;
    size_t      size = strs.size();

    for (int i = 0; i < size; ++i) {
        pos = strs.find(separator, i);
        if (pos < size) {
            std::string sub_str = strs.substr(i, pos - i);
            result.insert(sub_str);
            i = pos + separator.size() - 1;
        }
    }

    return result;
}

void ReplaceString(std::string &resource_str, const std::string &old_str, const std::string &new_str)
{
    std::string::size_type pos = 0;
    while ((pos = resource_str.find(old_str, pos)) != std::string::npos) {
        resource_str.replace(pos, old_str.length(), new_str);
        pos += new_str.length(); //advance position to continue after replacement
    }
}
}

namespace Slic3r {

//! macro used to mark string used at localization,
//! return same string
#define L(s) (s)
#define _(s) Slic3r::I18N::translate(s)

// Filament types are defined in MaterialType.


const std::vector<std::string> filament_extruder_override_keys = {
    // floats
    "filament_retraction_length",
    "filament_z_hop",
    "filament_z_hop_types",
    "filament_retract_lift_above",  //not in filament_options_with_variant, not used?
    "filament_retract_lift_below",  //not in filament_options_with_variant, not used?
    "filament_retract_lift_enforce",
    "filament_retraction_speed",
    "filament_deretraction_speed",
    "filament_retract_restart_extra",  //not in filament_options_with_variant, added on 20250816
    "filament_retraction_minimum_travel",
    "filament_retract_length_toolchange",
    "filament_retract_restart_extra_toolchange",
    // BBS: floats
    "filament_wipe_distance",
    // bools
    "filament_retract_when_changing_layer",
    "filament_wipe",
    // percents
    "filament_retract_before_wipe",
    // Orca
    "filament_retract_after_wipe",
    // BBS
    "filament_long_retractions_when_cut",
    "filament_retraction_distances_when_cut"
};

// Some filament override parameters are generated from filament_extruder_override_keys,
// while filament_retract_length_nc and the ironing overrides are defined separately.
// Keep the generator list unchanged and use this helper for behavior checks that need
// the full override set. A nil in one of these keys means the override is disabled, so
// child presets store and load it verbatim instead of treating nil as "inherit".
bool is_filament_extruder_override_key(const std::string &opt_key)
{
    return std::find(filament_extruder_override_keys.begin(), filament_extruder_override_keys.end(), opt_key) != filament_extruder_override_keys.end() ||
           opt_key == "filament_retract_length_nc" ||
           opt_key == "filament_ironing_flow" ||
           opt_key == "filament_ironing_spacing" ||
           opt_key == "filament_ironing_inset" ||
           opt_key == "filament_ironing_speed";
}

size_t get_extruder_index(const GCodeConfig& config, unsigned int filament_id)
{
    if (filament_id < config.filament_map.size()) {
        return config.filament_map.get_at(filament_id)-1;
    }
    return 0;
}

int starting_extruder_for_filament(const PrintConfig& config, int filament_id)
{
    const int extruder = config.filament_map.get_at(size_t(filament_id - 1));
    if (!is_auto_filament_map_mode(config.filament_map_mode.value) || config.filament_printable.empty())
        return extruder;
    const int printable = config.filament_printable.get_at(size_t(filament_id - 1));
    if (filament_printable_on_extruder(printable, extruder - 1))
        return extruder;
    const double diameter      = config.nozzle_diameter.get_at(size_t(extruder - 1));
    int          first_allowed = 0;
    for (int candidate = 1; candidate <= int(config.nozzle_diameter.size()); ++candidate) {
        if (!filament_printable_on_extruder(printable, candidate - 1))
            continue;
        if (is_approx(config.nozzle_diameter.get_at(size_t(candidate - 1)), diameter))
            return candidate;
        if (first_allowed == 0)
            first_allowed = candidate;
    }
    return first_allowed != 0 ? first_allowed : extruder;
}

std::vector<int> starting_filament_map(const PrintConfig& config)
{
    std::vector<int> map(config.filament_map.size());
    for (size_t filament = 0; filament < map.size(); ++filament)
        map[filament] = starting_extruder_for_filament(config, int(filament) + 1);
    return map;
}

double nozzle_diameter_for_filament(const PrintConfig& config, int filament_id, bool assigns_tools)
{
    // Multi nozzle diameter mode: the filament's chosen nozzle diameter wins. The map is only filled
    // in that mode; an empty or multi-valued ("0.4;0.6") entry means not chosen.
    if (filament_id >= 1) {
        const auto &selected = config.filament_diameter_map.values;
        const size_t idx = size_t(filament_id - 1);
        if (idx < selected.size() && !selected[idx].empty() && selected[idx].find(';') == std::string::npos) {
            const double diameter = string_to_double_decimal_point(selected[idx]);
            if (diameter > 0.)
                return diameter;
        }
    }
    int extruder = filament_id;
    const bool explicit_layer_heights = std::any_of(config.extruder_layer_height.values.begin(), config.extruder_layer_height.values.end(),
                                                    [](double height) { return height > 0.; });
    const bool manual_layers = explicit_layer_heights &&
        (config.filament_map_mode == fmmManual || config.filament_map_mode == fmmNozzleManual);
    if ((assigns_tools || manual_layers) && config.nozzle_diameter.size() > 1 &&
        filament_id >= 1 && static_cast<size_t>(filament_id - 1) < config.filament_map.size())
        extruder = starting_extruder_for_filament(config, filament_id);
    return config.nozzle_diameter.get_at(extruder - 1);
}

float nozzle_diameter_for_filament(const ConfigBase &config, unsigned int filament_id)
{
    if (multi_nozzle_diameter_mode_enabled(config) && filament_id != 0) {
        const size_t fil_idx = filament_id - 1;
        if (const auto *selected = config.option<ConfigOptionStrings>("filament_diameter_map")) {
            if (fil_idx < selected->values.size() && !selected->values[fil_idx].empty() &&
                selected->values[fil_idx].find(';') == std::string::npos) {
                const double diameter = string_to_double_decimal_point(selected->values[fil_idx].c_str());
                if (diameter > 0.0)
                    return float(diameter);
            }
        }
    }

    const size_t nozzle_idx = (filament_id == 0) ? 0 : filament_id - 1;
    if (const auto *nozzles = config.option<ConfigOptionFloats>("nozzle_diameter")) {
        if (!nozzles->values.empty())
            return float(nozzles->get_at(nozzle_idx));
    }
    return 0.f;
}

float nozzle_diameter_for_filament(const PrintConfig &config, unsigned int filament_id)
{
    return nozzle_diameter_for_filament(static_cast<const ConfigBase &>(config), filament_id);
}

ConfigOptionInts effective_physical_extruder_map(const ConfigOptionInts* explicit_pem, int nozzle_count)
{
    // One entry per logical extruder, so a profile has authored a map only when its length
    // matches. The single-element PrintConfig default does not, and is replaced rather than
    // treated as a one-extruder machine.
    if (explicit_pem && nozzle_count > 0 && (int) explicit_pem->values.size() == nozzle_count)
        return *explicit_pem;

    ConfigOptionInts derived;
    derived.values.resize(std::max(nozzle_count, 1));
    std::iota(derived.values.begin(), derived.values.end(), 0);
    return derived;
}

// The number in one field of a lane_feeds entry, or -1 when the field is blank, longer than 9 digits or not all digits.
static int lane_feeds_number(std::string field)
{
    field.erase(0, field.find_first_not_of(" \t\r\n"));
    field.erase(field.find_last_not_of(" \t\r\n") + 1);
    if (field.empty() || field.size() > 9 || !std::all_of(field.begin(), field.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return -1;
    return std::atoi(field.c_str());
}

// The lanes of a lane_feeds text, where a null positions_of_toolhead makes an entry that names a position void the list.
static std::vector<LaneFeed> parse_lane_feed_entries(const std::string &text, int toolhead_count, const std::vector<int> *positions_of_toolhead)
{
    std::vector<LaneFeed> lanes;
    size_t                entry_begin = 0;
    while (entry_begin <= text.size()) {
        size_t entry_end = text.find(',', entry_begin);
        if (entry_end == std::string::npos)
            entry_end = text.size();
        const std::string entry = text.substr(entry_begin, entry_end - entry_begin);
        const size_t      colon = entry.find(':');
        LaneFeed          lane;
        lane.toolhead = lane_feeds_number(entry.substr(0, colon));
        if (lane.toolhead < 1 || lane.toolhead > toolhead_count)
            return {};
        if (colon != std::string::npos) {
            if (positions_of_toolhead == nullptr)
                return {};
            const int positions = (*positions_of_toolhead)[size_t(lane.toolhead - 1)];
            lane.position       = lane_feeds_number(entry.substr(colon + 1));
            // A position on a toolhead that holds one nozzle voids the list, so each wiring is written one way.
            if (positions < 2 || lane.position < 1 || lane.position > positions)
                return {};
        }
        if (lanes.size() == MAXIMUM_EXTRUDER_NUMBER)
            return {};
        lanes.push_back(lane);
        entry_begin = entry_end + 1;
    }
    return lanes;
}

std::vector<LaneFeed> parse_lane_feed_list(const std::string &text, const std::vector<int> &positions_of_toolhead)
{
    return parse_lane_feed_entries(text, int(positions_of_toolhead.size()), &positions_of_toolhead);
}

std::string lane_feed_list_text(const std::vector<LaneFeed> &lanes)
{
    std::string text;
    for (const LaneFeed &lane : lanes) {
        if (!text.empty())
            text += ',';
        text += std::to_string(lane.toolhead);
        if (lane.position > 0)
            text += ':' + std::to_string(lane.position);
    }
    return text;
}

std::vector<int> parse_lane_feeds(const std::string &text, int toolhead_count)
{
    std::vector<int> toolheads;
    for (const LaneFeed &lane : parse_lane_feed_entries(text, toolhead_count, nullptr))
        toolheads.push_back(lane.toolhead);
    return toolheads;
}

bool filament_printable_on_extruder(int printable, int extruder_id)
{
    if (extruder_id < 0 || extruder_id >= 32)
        return true;
    if (extruder_id >= 2 && (unsigned(printable) >> 2) == 0)
        return true;
    return (printable >> extruder_id & 1) != 0;
}

std::map<int, std::vector<size_t>> filaments_sharing_a_toolhead(const std::vector<int> &toolheads, const std::vector<size_t> &filament_indices)
{
    std::map<int, std::vector<size_t>> filaments_of_toolhead;
    for (const size_t filament : filament_indices)
        if (filament < toolheads.size())
            filaments_of_toolhead[toolheads[filament]].push_back(filament);
    for (auto it = filaments_of_toolhead.begin(); it != filaments_of_toolhead.end();)
        it = it->second.size() < 2 ? filaments_of_toolhead.erase(it) : std::next(it);
    return filaments_of_toolhead;
}

// Orca: input shaping values types by flavor
std::vector<std::string> get_shaper_type_values_for_flavor(GCodeFlavor flavor)
{
    switch (flavor) {
    case GCodeFlavor::gcfKlipper:
        return {"Default", "MZV", "ZV", "ZVD", "EI", "2HUMP_EI", "3HUMP_EI"};
    case GCodeFlavor::gcfRepRapFirmware:
        return {"Default", "MZV", "ZV", "ZVD", "ZVDD", "ZVDDD", "EI2", "EI3", "DAA"};
    case GCodeFlavor::gcfMarlinFirmware:
        return {"ZV"};
    case GCodeFlavor::gcfMarlinLegacy:
        return {};
    default:
        break;
    }
    return {"Default"};
}

static t_config_enum_names enum_names_from_keys_map(const t_config_enum_values &enum_keys_map)
{
    t_config_enum_names names;
    int cnt = 0;
    for (const auto& kvp : enum_keys_map)
        cnt = std::max(cnt, kvp.second);
    cnt += 1;
    names.assign(cnt, "");
    for (const auto& kvp : enum_keys_map)
        names[kvp.second] = kvp.first;
    return names;
}

#define CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(NAME)     static t_config_enum_names s_keys_names_##NAME = enum_names_from_keys_map(s_keys_map_##NAME);     template<> const t_config_enum_values& ConfigOptionEnum<NAME>::get_enum_values() { return s_keys_map_##NAME; }     template<> const t_config_enum_names& ConfigOptionEnum<NAME>::get_enum_names() { return s_keys_names_##NAME; }

static t_config_enum_values s_keys_map_PrinterTechnology {
    { "FFF",            ptFFF },
    { "SLA",            ptSLA }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrinterTechnology)

static t_config_enum_values s_keys_map_PrintHostType {
    { "prusalink",      htPrusaLink },
    { "prusaconnect",   htPrusaConnect },
    { "octoprint",      htOctoPrint },
    { "crealityprint",  htCrealityPrint },
    { "duet",           htDuet },
    { "ultimaker",      htUltiMaker },
    { "flashair",       htFlashAir },
    { "astrobox",       htAstroBox },
    { "repetier",       htRepetier },
    { "mks",            htMKS },
    { "esp3d",          htESP3D },
    { "obico",          htObico },
    { "flashforge",     htFlashforge },
    { "simplyprint",    htSimplyPrint },
    { "elegoolink",     htElegooLink },
    { "3dprinteros",    ht3DPrinterOS },
    { "moonraker",      htMoonraker }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrintHostType)

static t_config_enum_values s_keys_map_AuthorizationType {
    { "key",            atKeyPassword },
    { "user",           atUserPassword }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(AuthorizationType)

static t_config_enum_values s_keys_map_GCodeFlavor {
    { "marlin",         gcfMarlinLegacy },
    { "klipper",        gcfKlipper },
    { "reprapfirmware", gcfRepRapFirmware },
    { "repetier",       gcfRepetier },
    { "marlin2",        gcfMarlinFirmware },
    { "reprap",         gcfRepRapSprinter },
    { "teacup",         gcfTeacup },
    { "makerware",      gcfMakerWare },
    { "sailfish",       gcfSailfish },
    { "smoothie",       gcfSmoothie },
    { "mach3",          gcfMach3 },
    { "machinekit",     gcfMachinekit },
    { "no-extrusion",   gcfNoExtrusion }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(GCodeFlavor)

static t_config_enum_values s_keys_map_BedTempFormula {
    { "by_first_filament",int(BedTempFormula::btfFirstFilament) },
    { "by_highest_temp", int(BedTempFormula::btfHighestTemp)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BedTempFormula)

// Orca
static t_config_enum_values s_keys_map_PowerLossRecoveryMode {
    { "printer_configuration", int(PowerLossRecoveryMode::PrinterConfiguration) },
    { "enable",                 int(PowerLossRecoveryMode::Enable) },
    { "disable",                int(PowerLossRecoveryMode::Disable) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PowerLossRecoveryMode)

// Orca
static t_config_enum_values s_keys_map_ArcFittingMode {
    { "disabled",      int(ArcFittingMode::Disabled) },
    { "enabled",       int(ArcFittingMode::Enabled) },
    { "sparse_infill", int(ArcFittingMode::SparseInfill) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ArcFittingMode)

static t_config_enum_values s_keys_map_CenterOfSurfacePattern{
    {"each_surface", int(CenterOfSurfacePattern::Each_Surface)},
    {"each_model", int(CenterOfSurfacePattern::Each_Model)},
    {"each_assembly", int(CenterOfSurfacePattern::Each_Assembly)}};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(CenterOfSurfacePattern)

static t_config_enum_values s_keys_map_FuzzySkinType {
    { "none",           int(FuzzySkinType::None) },
    { "external",       int(FuzzySkinType::External) },
    { "hole",           int(FuzzySkinType::Hole) },
    { "all",            int(FuzzySkinType::All) },
    { "allwalls",       int(FuzzySkinType::AllWalls)},
    { "disabled_fuzzy", int(FuzzySkinType::Disabled_fuzzy)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinType)

static t_config_enum_values s_keys_map_NoiseType {
    { "classic",        int(NoiseType::Classic) },
    { "perlin",         int(NoiseType::Perlin) },
    { "billow",         int(NoiseType::Billow) },
    { "ridgedmulti",    int(NoiseType::RidgedMulti) },
    { "voronoi",        int(NoiseType::Voronoi) },
    { "ripple",         int(NoiseType::Ripple) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(NoiseType)

static t_config_enum_values s_keys_map_WipeTowerType {
    { "type1",          int(WipeTowerType::Type1) },
    { "type2",          int(WipeTowerType::Type2) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(WipeTowerType)


static t_config_enum_values s_keys_map_FuzzySkinMode {
    { "displacement",   int(FuzzySkinMode::Displacement) },
    { "extrusion",      int(FuzzySkinMode::Extrusion) },
    { "combined",       int(FuzzySkinMode::Combined)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FuzzySkinMode)

static t_config_enum_values s_keys_map_TopSurfaceExpansionDirection {
    { "inward_and_outward", int(TopSurfaceExpansionDirection::InwardAndOutward) },
    { "inward",             int(TopSurfaceExpansionDirection::Inward) },
    { "outward",            int(TopSurfaceExpansionDirection::Outward) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(TopSurfaceExpansionDirection)

static t_config_enum_values s_keys_map_InfillPattern {
    { "monotonic", ipMonotonic },
    { "monotonicline", ipMonotonicLine },
    { "rectilinear", ipRectilinear },
    { "alignedrectilinear", ipAlignedRectilinear },
    { "zigzag", ipZigZag },
    { "crosszag", ipCrossZag },
    { "lockedzag", ipLockedZag },
    { "line", ipLine },
    { "grid", ipGrid },
    { "triangles", ipTriangles },
    { "tri-hexagon", ipStars },
    { "cubic", ipCubic },
    { "adaptivecubic", ipAdaptiveCubic },
    { "quartercubic", ipQuarterCubic },
    { "supportcubic", ipSupportCubic },
    { "lightning", ipLightning },
    { "honeycomb", ipHoneycomb },
    { "3dhoneycomb", ip3DHoneycomb },
    { "lateral-honeycomb", ipLateralHoneycomb },
    { "lateral-lattice", ipLateralLattice },
    { "crosshatch", ipCrossHatch },
    { "tpmsd", ipTpmsD },
    { "tpmsfk", ipTpmsFK },
    { "gyroid", ipGyroid },
    { "concentric", ipConcentric },
    { "contourconcentric", ipContourConcentric },
    { "spiralinset", ipSpiralInset },
    { "hilbertcurve", ipHilbertCurve },
    { "archimedeanchords", ipArchimedeanChords },
    { "octagramspiral", ipOctagramSpiral },
    { "wave", ipWave },
    { "wavezigzag", ipWaveZigZag },
    { "onewayrectilinear", ipOneWayRectilinear },
    { "auto", ipAuto },
    { "same", ipSame }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InfillPattern)

static t_config_enum_values s_keys_map_IroningType {
    { "no ironing",     int(IroningType::NoIroning) },
    { "top",            int(IroningType::TopSurfaces) },
    { "topmost",        int(IroningType::TopmostOnly) },
    { "solid",          int(IroningType::AllSolid) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(IroningType)

//BBS
static t_config_enum_values s_keys_map_WallInfillOrder {
    { "inner wall/outer wall/infill",     int(WallInfillOrder::InnerOuterInfill) },
    { "outer wall/inner wall/infill",     int(WallInfillOrder::OuterInnerInfill) },
    { "inner-outer-inner wall/infill",     int(WallInfillOrder::InnerOuterInnerInfill) },
    { "infill/inner wall/outer wall",     int(WallInfillOrder::InfillInnerOuter) },
    { "infill/outer wall/inner wall",     int(WallInfillOrder::InfillOuterInner) },
    { "inner-outer-inner wall/infill",     int(WallInfillOrder::InnerOuterInnerInfill)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(WallInfillOrder)

//BBS
static t_config_enum_values s_keys_map_WallSequence {
    { "inner wall/outer wall",     int(WallSequence::InnerOuter) },
    { "outer wall/inner wall",     int(WallSequence::OuterInner) },
    { "inner-outer-inner wall",    int(WallSequence::InnerOuterInner)}

};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(WallSequence)

//Orca
static t_config_enum_values s_keys_map_WallDirection{
    { "ccw",  int(WallDirection::CounterClockwise) },
    { "cw",   int(WallDirection::Clockwise)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(WallDirection)

//Orca
static t_config_enum_values s_keys_map_SurfaceFillOrder{
    { "default",  int(SurfaceFillOrder::Default) },
    { "outward",  int(SurfaceFillOrder::Outward) },
    { "inward",   int(SurfaceFillOrder::Inward) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SurfaceFillOrder)

//Orca
static t_config_enum_values s_keys_map_InfillStrategy{
    { "default",      int(InfillStrategy::Default) },
    { "crossing",     int(InfillStrategy::Crossing) },
    { "non_crossing", int(InfillStrategy::NonCrossing) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InfillStrategy)

static t_config_enum_values s_keys_map_AdaptiveInfillMode{
    { "disabled",       int(AdaptiveInfillMode::Disabled) },
    { "distance_warp",  int(AdaptiveInfillMode::DistanceWarp) },
    { "smooth_blend",   int(AdaptiveInfillMode::SmoothBlend) },
    { "stepped_shells", int(AdaptiveInfillMode::SteppedShells) },
    { "lobes",          int(AdaptiveInfillMode::Lobes) },
    { "normal_z",       int(AdaptiveInfillMode::NormalZ) },
    { "normal_y",       int(AdaptiveInfillMode::NormalY) },
    { "normal_x",       int(AdaptiveInfillMode::NormalX) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(AdaptiveInfillMode)

static t_config_enum_values s_keys_map_AdaptiveInfillGradient{
    { "linear",      int(AdaptiveInfillGradient::Linear) },
    { "quadratic",   int(AdaptiveInfillGradient::Quadratic) },
    { "exponential", int(AdaptiveInfillGradient::Exponential) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(AdaptiveInfillGradient)

//BBS
static t_config_enum_values s_keys_map_PrintSequence {
    { "by layer",     int(PrintSequence::ByLayer) },
    { "by object",    int(PrintSequence::ByObject) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrintSequence)

static t_config_enum_values s_keys_map_PrintOrder{
    { "default",     int(PrintOrder::Default) },
    { "as_obj_list", int(PrintOrder::AsObjectList)},
    { "best_of",       int(PrintOrder::BestOfStrategies)},
    { "snake", int(PrintOrder::Snake)},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrintOrder)

static t_config_enum_values s_keys_map_SlicingMode {
    { "regular",        int(SlicingMode::Regular) },
    { "even_odd",       int(SlicingMode::EvenOdd) },
    { "close_holes",    int(SlicingMode::CloseHoles) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SlicingMode)

static t_config_enum_values s_keys_map_BeltRotationAxis {
    { "none", int(BeltRotationAxis::None) },
    { "x",    int(BeltRotationAxis::X) },
    { "y",    int(BeltRotationAxis::Y) },
    { "z",    int(BeltRotationAxis::Z) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BeltRotationAxis)

static t_config_enum_values s_keys_map_RemapAxis {
    { "pos_x", int(RemapAxis::PosX) },
    { "pos_y", int(RemapAxis::PosY) },
    { "pos_z", int(RemapAxis::PosZ) },
    { "neg_x", int(RemapAxis::NegX) },
    { "neg_y", int(RemapAxis::NegY) },
    { "neg_z", int(RemapAxis::NegZ) },
    { "rev_x", int(RemapAxis::RevX) },
    { "rev_y", int(RemapAxis::RevY) },
    { "rev_z", int(RemapAxis::RevZ) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(RemapAxis)

static t_config_enum_values s_keys_map_SupportMaterialPattern {
    { "rectilinear",        smpRectilinear },
    { "rectilinear-grid",   smpRectilinearGrid },
    { "honeycomb",          smpHoneycomb },
    { "lightning",          smpLightning },
    { "default",            smpDefault},
    { "hollow",               smpNone},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialPattern)

static t_config_enum_values s_keys_map_SupportMaterialStyle {
    { "default",        smsDefault },
    { "grid",           smsGrid },
    { "snug",           smsSnug },
    { "organic",        smsTreeOrganic },
    { "tree_slim",      smsTreeSlim },
    { "tree_strong",    smsTreeStrong },
    { "tree_hybrid",    smsTreeHybrid }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialStyle)

static t_config_enum_values s_keys_map_SupportMaterialInterfacePattern {
    { "auto",           smipAuto },
    { "rectilinear",    smipRectilinear },
    { "concentric",     smipConcentric },
    { "spiralinset",    smipSpiralInset },
    { "rectilinear_interlaced", smipRectilinearInterlaced},
    { "grid",           smipGrid }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportMaterialInterfacePattern)

static t_config_enum_values s_keys_map_SupportType{
    { "normal(auto)",   stNormalAuto },
    { "tree(auto)", stTreeAuto },
    { "normal(manual)", stNormal },
    { "tree(manual)", stTree }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SupportType)

static t_config_enum_values s_keys_map_SeamPosition {
    { "nearest",        spNearest },
    { "aligned",        spAligned },
    { "aligned_back",   spAlignedBack },
    { "back",           spRear },
    { "random",         spRandom }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SeamPosition)

// Orca
static t_config_enum_values s_keys_map_SeamScarfType{
    { "none",           int(SeamScarfType::None) },
    { "external",       int(SeamScarfType::External) },
    { "all",            int(SeamScarfType::All) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SeamScarfType)

// Orca
static t_config_enum_values s_keys_map_EnsureVerticalShellThickness{
    { "none",           int(EnsureVerticalShellThickness::evstNone) },
    { "ensure_critical_only",         int(EnsureVerticalShellThickness::evstCriticalOnly) },
    { "ensure_moderate",            int(EnsureVerticalShellThickness::evstModerate) },
    { "ensure_all",         int(EnsureVerticalShellThickness::evstAll) },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(EnsureVerticalShellThickness)

// Orca
static t_config_enum_values s_keys_map_InternalBridgeFilter {
    { "disabled",        ibfDisabled },
    { "limited",        ibfLimited },
    { "nofilter",           ibfNofilter },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InternalBridgeFilter)

static t_config_enum_values s_keys_map_EnableExtraBridgeLayer {
    { "disabled",        eblDisabled },
    { "external_bridge_only",        eblExternalBridgeOnly },
    { "internal_bridge_only",        eblInternalBridgeOnly },
    { "apply_to_all",           eblApplyToAll },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(EnableExtraBridgeLayer)

// Orca
static t_config_enum_values s_keys_map_GapFillTarget {
    { "everywhere",        gftEverywhere },
    { "topbottom",        gftTopBottom },
    { "nowhere",           gftNowhere },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(GapFillTarget)

static const t_config_enum_values s_keys_map_SLADisplayOrientation = {
    { "landscape",      sladoLandscape},
    { "portrait",       sladoPortrait}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SLADisplayOrientation)

static const t_config_enum_values s_keys_map_SLAPillarConnectionMode = {
    {"zigzag",          slapcmZigZag},
    {"cross",           slapcmCross},
    {"dynamic",         slapcmDynamic}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SLAPillarConnectionMode)

static const t_config_enum_values s_keys_map_SLAMaterialSpeed = {
    {"slow", slamsSlow},
    {"fast", slamsFast}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SLAMaterialSpeed);

static const t_config_enum_values s_keys_map_BrimType = {
    {"no_brim",         btNoBrim},
    {"outer_only",      btOuterOnly},
    {"inner_only",      btInnerOnly},
    {"outer_and_inner", btOuterAndInner},
    {"auto_brim", btAutoBrim},  // BBS
    {"brim_ears", btEar},     // Orca
    {"painted", btPainted},  // BBS
    {"leading_edge_only", btLeadingEdgeOnly},  // belt printers
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BrimType)

// using 0,1 to compatible with old files
static const t_config_enum_values s_keys_map_TimelapseType = {
    {"0",       tlTraditional},
    {"1",       tlSmooth}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(TimelapseType)

static const t_config_enum_values s_keys_map_SideScrapeFace = {
    {"left_right", sssfLeftRight},
    {"front_back", sssfFrontBack}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SideScrapeFace)

static const t_config_enum_values s_keys_map_SkirtType = {
    { "combined", stCombined },
    { "perobject", stPerObject }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SkirtType)

static const t_config_enum_values s_keys_map_DraftShield = {
    { "disabled", dsDisabled },
    { "enabled",  dsEnabled  }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(DraftShield)

static const t_config_enum_values s_keys_map_ForwardCompatibilitySubstitutionRule = {
    { "disable",        ForwardCompatibilitySubstitutionRule::Disable },
    { "enable",         ForwardCompatibilitySubstitutionRule::Enable },
    { "enable_silent",  ForwardCompatibilitySubstitutionRule::EnableSilent }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ForwardCompatibilitySubstitutionRule)

static const t_config_enum_values s_keys_map_OverhangFanThreshold = {
    { "0%",         Overhang_threshold_none },
    { "10%",        Overhang_threshold_1_4  },
    { "25%",        Overhang_threshold_2_4  },
    { "50%",        Overhang_threshold_3_4  },
    { "75%",        Overhang_threshold_4_4  },
    { "95%",        Overhang_threshold_bridge  }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(OverhangFanThreshold)

// BBS
static const t_config_enum_values s_keys_map_BedType = {
    { "Default Plate",      btDefault },
    { "Supertack Plate",    btSuperTack },
    { "Cool Plate",         btPC },
    { "Engineering Plate",  btEP  },
    { "High Temp Plate",    btPEI  },
    { "Textured PEI Plate", btPTE },
    { "Textured Cool Plate", btPCT }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BedType)

// BBS
static const t_config_enum_values s_keys_map_LayerSeq = {
    { "Auto",              flsAuto },
    { "Customize",         flsCustomize },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(LayerSeq)

static t_config_enum_values s_keys_map_NozzleType {
    { "undefine",       int(NozzleType::ntUndefine) },
    { "hardened_steel", int(NozzleType::ntHardenedSteel) },
    { "stainless_steel", int(NozzleType::ntStainlessSteel)},
    { "tungsten_carbide", int(NozzleType::ntTungstenCarbide)},
    { "brass",          int(NozzleType::ntBrass) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(NozzleType)

static t_config_enum_values s_keys_map_FanDirection {
    { "undefine",       int(FanDirection::fdUndefine) },
    { "left",           int(FanDirection::fdLeft) },
    { "right",          int(FanDirection::fdRight) },
    { "both",           int(FanDirection::fdBoth) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FanDirection)

static t_config_enum_values s_keys_map_PrinterStructure {
    {"undefine",        int(PrinterStructure::psUndefine)},
    {"corexy",          int(PrinterStructure::psCoreXY)},
    {"i3",              int(PrinterStructure::psI3)},
    {"hbot",            int(PrinterStructure::psHbot)},
    {"delta",           int(PrinterStructure::psDelta)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrinterStructure)

static t_config_enum_values s_keys_map_InputShaperType {
    {"Default", int(InputShaperType::Default)},
    {"MZV",     int(InputShaperType::MZV)},
    {"ZV",      int(InputShaperType::ZV)},
    {"ZVD",     int(InputShaperType::ZVD)},
    {"ZVDD",    int(InputShaperType::ZVDD)},
    {"ZVDDD",   int(InputShaperType::ZVDDD)},
    {"EI",     int(InputShaperType::EI)},
    {"EI2",     int(InputShaperType::EI2)},
    {"2HUMP_EI",int(InputShaperType::TwoHumpEI)},
    {"EI3",     int(InputShaperType::EI3)},
    {"3HUMP_EI",int(InputShaperType::ThreeHumpEI)},
    {"DAA",     int(InputShaperType::DAA)},
    {"Disable", int(InputShaperType::Disable)}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(InputShaperType)

static t_config_enum_values s_keys_map_PerimeterGeneratorType{
    { "classic", int(PerimeterGeneratorType::Classic) },
    { "arachne", int(PerimeterGeneratorType::Arachne) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PerimeterGeneratorType)

static t_config_enum_values s_keys_map_ToolChangeOrderingType {
    { "default", int(ToolChangeOrderingType::Default) },
    { "cyclic",  int(ToolChangeOrderingType::Cyclic) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ToolChangeOrderingType)

static const t_config_enum_values s_keys_map_ZHopType = {
    { "Auto Lift",          zhtAuto },
    { "Normal Lift",        zhtNormal },
    { "Slope Lift",         zhtSlope },
    { "Spiral Lift",        zhtSpiral }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ZHopType)

static const t_config_enum_values s_keys_map_RetractLiftEnforceType = {
    {"All Surfaces",        rletAllSurfaces},
    {"Top Only",         rletTopOnly},
    {"Bottom Only",      rletBottomOnly},
    {"Top and Bottom",      rletTopAndBottom}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(RetractLiftEnforceType)

static const t_config_enum_values  s_keys_map_GCodeThumbnailsFormat = {
    { "PNG", int(GCodeThumbnailsFormat::PNG) },
    { "JPG", int(GCodeThumbnailsFormat::JPG) },
    { "QOI", int(GCodeThumbnailsFormat::QOI) },
    { "BTT_TFT", int(GCodeThumbnailsFormat::BTT_TFT) },
    { "COLPIC", int(GCodeThumbnailsFormat::ColPic) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(GCodeThumbnailsFormat)

static const t_config_enum_values s_keys_map_CounterboreHoleBridgingOption{
    { "none", chbNone },
    { "partiallybridge", chbBridges },
    { "sacrificiallayer", chbFilled },
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(CounterboreHoleBridgingOption)

static const t_config_enum_values s_keys_map_WipeTowerWallType{
    {"rectangle", wtwRectangle},
    {"cone", wtwCone},
    {"rib", wtwRib},
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(WipeTowerWallType)

static const t_config_enum_values s_keys_map_SideScrapeFace = {
    {"left_right", sssfLeftRight},
    {"front_back", sssfFrontBack}
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(SideScrapeFace)

static const t_config_enum_values s_keys_map_ExtruderType = {
    { "Direct Drive",   etDirectDrive },
    { "Bowden",        etBowden }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ExtruderType)

static const t_config_enum_values s_keys_map_NozzleVolumeType = {
    { "Standard",  nvtStandard },
    { "High Flow", nvtHighFlow },
    { "TPU High Flow", nvtTPUHighFlow },
    { "TPU285", nvtTPU285 },
    { "Hybrid", nvtHybrid },
    { "E3D High Flow", nvtE3DHighFlow },
    { "Extra High Flow", nvtExtraHighFlow }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(NozzleVolumeType)

NozzleVolumeType legacy_fallback_nozzle_volume_type(NozzleVolumeType nozzle_volume_type)
{
    static_assert(nvtTPUHighFlow == 3, "Re-check the legacy nozzle volume type cut-off");
    return nozzle_volume_type > nvtTPUHighFlow ? nvtStandard : nozzle_volume_type;
}

static const t_config_enum_values s_keys_map_FilamentMapMode = {
    { "Auto For Flush", fmmAutoForFlush },
    { "Auto For Match", fmmAutoForMatch },
    { "Manual", fmmManual },
    { "Nozzle Manual", fmmNozzleManual }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(FilamentMapMode)

static const t_config_enum_values s_keys_map_BedExcludeVolumeMode = {
    { "shared",          int(BedExcludeVolumeMode::Shared) },
    { "toolhead_offset", int(BedExcludeVolumeMode::ToolheadOffset) },
    { "per_extruder",    int(BedExcludeVolumeMode::PerExtruder) }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(BedExcludeVolumeMode)

// IMEX: keep the legacy hyphenated wire strings so existing presets / 3MFs
// deserialize unchanged after the coString -> coEnum migration.
static const t_config_enum_values s_keys_map_ImexToolLayout = {
    { "front-left",  int(ImexToolLayout::FrontLeft)  },
    { "front-right", int(ImexToolLayout::FrontRight) },
    { "rear-left",   int(ImexToolLayout::RearLeft)   },
    { "rear-right",  int(ImexToolLayout::RearRight)  }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ImexToolLayout)

static const t_config_enum_values s_keys_map_ImexVizTheme = {
    { "standard",      int(ImexVizTheme::Standard)      },
    { "deuteranopia",  int(ImexVizTheme::Deuteranopia)  },
    { "tritanopia",    int(ImexVizTheme::Tritanopia)    },
    { "high_contrast", int(ImexVizTheme::HighContrast)  }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(ImexVizTheme)

// PrimeVolumeMode. Serialized string keys must stay stable; they round-trip through .3mf.
static const t_config_enum_values s_keys_map_PrimeVolumeMode = {
    { "Default", pvmDefault },
    { "Saving",  pvmSaving },
    { "Fast",    pvmFast }
};
CONFIG_OPTION_ENUM_DEFINE_STATIC_MAPS(PrimeVolumeMode)


//BBS
std::string get_extruder_variant_string(ExtruderType extruder_type, NozzleVolumeType nozzle_volume_type)
{
    std::string variant_string;

    if (extruder_type > etMaxExtruderType) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", unsupported ExtruderType=%1%")%extruder_type;
        //extruder_type = etDirectDrive;
        return variant_string;
    }
    auto nozzle_volume_types = get_valid_nozzle_volume_type();
    if (nozzle_volume_types.count(nozzle_volume_type) == 0) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", unsupported NozzleVolumeType=%1%")%nozzle_volume_type;
        //extruder_type = etDirectDrive;
        return variant_string;
    }
    variant_string = s_keys_names_ExtruderType[extruder_type];
    variant_string+= " ";
    variant_string+= s_keys_names_NozzleVolumeType[nozzle_volume_type];
    return variant_string;
}

int find_variant_index(const std::string& variant, int variant_id_1based, const std::vector<std::string>& variant_list, const std::vector<int>& variant_ids_1based)
{
    const int count = int(variant_list.empty() ? variant_ids_1based.size() : variant_list.size());
    if (count == 0)
        return 0;
    auto same_id = [&](int index) {
        return variant_id_1based < 0 || variant_ids_1based.empty() || (index < int(variant_ids_1based.size()) && variant_ids_1based[index] == variant_id_1based);
    };
    for (int index = 0; index < int(variant_list.size()); ++index)
        if (variant_list[index] == variant && same_id(index))
            return index;
    // Without this variant, use the id's own first variant (usually Standard), not variant index 0,
    // which belongs to the first filament or extruder.
    for (int index = 0; index < count; ++index)
        if (same_id(index))
            return index;
    return -1;
}

std::vector<int> map_variant_indices(const std::vector<std::string>& variants, const std::vector<int>& ids,
                                     const std::vector<std::string>& from_variants, const std::vector<int>& from_ids)
{
    const size_t count = variants.empty() ? ids.size() : variants.size();
    std::vector<int> variant_index(count);
    for (size_t index = 0; index < count; ++index) {
        if (!ids.empty() && index >= ids.size()) {
            variant_index[index] = -1;
            continue;
        }
        variant_index[index] = find_variant_index(index < variants.size() ? variants[index] : std::string(),
                                                  ids.empty() ? -1 : ids[index], from_variants, from_ids);
    }
    return variant_index;
}

int get_config_index_base(NozzleVolumeType volume_type, ExtruderType extruder_type, int variant_id_1based, const std::vector<std::string>& variant_list, const std::vector<int>& variant_ids_1based)
{
    assert(variant_list.size() == variant_ids_1based.size());
    const int index = find_variant_index(get_extruder_variant_string(extruder_type, volume_type), variant_id_1based, variant_list, variant_ids_1based);
    return std::max(index, 0);
}

bool has_multi_nozzle_extruder(const std::vector<int> &max_nozzle_counts)
{
    for (int count : max_nozzle_counts)
        if (count > 1 && count != ConfigOptionIntsNullable::nil_value())
            return true;
    return false;
}

bool has_multi_nozzle_extruder(const ConfigBase &config)
{
    // Read through the base vector type: the option is nullable, and a cast to the plain ConfigOptionInts never matches.
    const auto *max_nozzle_counts = dynamic_cast<const ConfigOptionVector<int> *>(config.option("extruder_max_nozzle_count"));
    return max_nozzle_counts != nullptr && has_multi_nozzle_extruder(max_nozzle_counts->values);
}

// Rack slots of one extruder: its extruder_max_nozzle_count, at least 1.
// Plain functions and loops here: Apple clang 26.6 crashed compiling the lambda version of this code.
static int default_nozzle_slot_count(const ConfigOptionIntsNullable *max_counts, int extruder_id)
{
    if (max_counts == nullptr || extruder_id >= int(max_counts->values.size()) || max_counts->is_nil(extruder_id))
        return 1;
    return std::max(1, max_counts->values[extruder_id]);
}

static int default_nozzle_extruder_count(const ConfigBase &config)
{
    const auto *diameters = dynamic_cast<const ConfigOptionVectorBase *>(config.option("nozzle_diameter"));
    return diameters != nullptr ? std::max(1, int(diameters->size())) : 1;
}

std::vector<NozzleVolumeType> get_default_nozzle_volume_slots(const ConfigBase &config, int extruder_id)
{
    const auto *max_counts     = dynamic_cast<const ConfigOptionIntsNullable *>(config.option("extruder_max_nozzle_count"));
    const int   extruder_count = default_nozzle_extruder_count(config);
    if (extruder_id < 0 || extruder_id >= extruder_count)
        return {};

    std::vector<NozzleVolumeType> slots(size_t(default_nozzle_slot_count(max_counts, extruder_id)), nvtStandard);
    const auto *opt   = dynamic_cast<const ConfigOptionEnumsGeneric *>(config.option("default_nozzle_volume_type"));
    const int   count = opt != nullptr ? int(opt->values.size()) : 0;
    if (count == 0)
        return slots;

    // One value, or one per extruder: every slot of the extruder takes it.
    if (count <= extruder_count) {
        const NozzleVolumeType type = NozzleVolumeType(opt->values[size_t(std::min(extruder_id, count - 1))]);
        for (size_t slot = 0; slot < slots.size(); ++slot)
            slots[slot] = type;
        return slots;
    }

    // One value per rack slot, extruders back to back.
    int offset = 0;
    int total  = 0;
    for (int eid = 0; eid < extruder_count; ++eid) {
        if (eid == extruder_id)
            offset = total;
        total += default_nozzle_slot_count(max_counts, eid);
    }
    if (count != total) {
        BOOST_LOG_TRIVIAL(warning) << "default_nozzle_volume_type has " << count << " values, expected 1, "
                                   << extruder_count << " or " << total;
        return slots;
    }
    for (size_t slot = 0; slot < slots.size(); ++slot)
        slots[slot] = NozzleVolumeType(opt->values[size_t(offset) + slot]);
    return slots;
}

NozzleVolumeType get_extruder_default_nozzle_volume_type(const ConfigBase &config, int extruder_id)
{
    const std::vector<NozzleVolumeType> slots = get_default_nozzle_volume_slots(config, extruder_id);
    if (slots.empty())
        return nvtStandard;
    for (size_t slot = 1; slot < slots.size(); ++slot)
        if (slots[slot] != slots.front())
            return nvtHybrid;
    return slots.front();
}

std::vector<int> get_default_nozzle_volume_types_per_extruder(const ConfigBase &config)
{
    const int        extruder_count = default_nozzle_extruder_count(config);
    std::vector<int> types;
    for (int eid = 0; eid < extruder_count; ++eid)
        types.push_back(int(get_extruder_default_nozzle_volume_type(config, eid)));
    return types;
}

void sync_mixed_filament_nozzle_diameters(DynamicPrintConfig &config)
{
    auto       *selected   = config.option<ConfigOptionStrings>("filament_diameter_map");
    const auto *is_mixed   = config.option<ConfigOptionBools>("filament_is_mixed");
    const auto *components = config.option<ConfigOptionStrings>("filament_mixed_components");
    if (selected == nullptr || is_mixed == nullptr || components == nullptr)
        return;
    const size_t slot_count = std::max(selected->values.size(), std::max(is_mixed->values.size(), components->values.size()));
    if (std::none_of(is_mixed->values.begin(), is_mixed->values.end(), [](unsigned char v) { return v != 0; }))
        return;
    selected->values.resize(slot_count);
    for (size_t index = 0; index < slot_count; ++index) {
        if (index >= is_mixed->values.size() || !is_mixed->values[index])
            continue;
        selected->values[index].clear();
        if (index >= components->values.size())
            continue;
        const std::vector<unsigned int> component_ids = parse_mixed_components(components->values[index]);
        std::string common;
        bool        valid = component_ids.size() >= 2;
        for (unsigned int component_id : component_ids) {
            const size_t component_index = component_id > 0 ? size_t(component_id - 1) : size_t(-1);
            if (component_id == 0 || component_index >= selected->values.size() ||
                (component_index < is_mixed->values.size() && is_mixed->values[component_index])) {
                valid = false;
                break;
            }
            const std::string &component_diameter = selected->values[component_index];
            const double       diameter           = string_to_double_decimal_point(component_diameter);
            if (diameter <= 0. || component_diameter.find(';') != std::string::npos) {
                valid = false;
                break;
            }
            const std::string normalized = float_to_string_decimal_point(diameter, 2);
            if (common.empty())
                common = normalized;
            else if (normalized != common) {
                valid = false;
                break;
            }
        }
        if (valid)
            selected->values[index] = common;
    }
}

bool multi_nozzle_diameter_mode_enabled(const ConfigOptionResolver &config)
{
    const auto *opt = config.option<ConfigOptionBool>("multi_nozzle_diameter_mode");
    return opt != nullptr && opt->value;
}

double primary_nozzle_diameter(const ConfigBase &config)
{
    if (const auto *opt = config.option<ConfigOptionString>("printer_variant")) {
        const double variant = string_to_double_decimal_point(opt->value);
        if (variant > 0.0)
            return variant;
    }
    if (const auto *diam = dynamic_cast<const ConfigOptionFloats *>(config.option("nozzle_diameter")); diam && !diam->values.empty())
        return diam->values.front();
    if (const auto *diam = config.option<ConfigOptionFloatsNullable>("nozzle_diameter"); diam && !diam->values.empty())
        return diam->values.front();
    return 0.0;
}

double layer_grid_nozzle_diameter(const ConfigBase &config)
{
    const double primary = primary_nozzle_diameter(config);
    if (!multi_nozzle_diameter_mode_enabled(config) || primary <= EPSILON)
        return primary;
    // Pinned to the 0.2 nozzle even when the rack does not carry one, so band counts do not rescale
    // the moment one is mounted.
    return 0.2;
}

int layer_grid_subdivision(const ConfigBase &config)
{
    const double primary = primary_nozzle_diameter(config);
    const double anchor  = layer_grid_nozzle_diameter(config);
    if (primary <= EPSILON || anchor <= EPSILON)
        return 1;
    return std::max(1, int(primary / anchor + 0.5));
}

namespace {
template<typename T>
T multi_nozzle_value(double nozzle_diameter, T preset_value, const std::array<T, 4> &values)
{
    constexpr std::array<double, 4> diameters { 0.2, 0.4, 0.6, 0.8 };
    for (size_t i = 0; i < diameters.size(); ++i)
        if (std::abs(nozzle_diameter - diameters[i]) < 1e-3)
            return values[i];
    return preset_value;
}
} // namespace

int multi_nozzle_wall_loops(double nozzle_diameter, int preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<int, 4> { 4, 2, 2, 2 }); }
int multi_nozzle_top_shell_layers(double nozzle_diameter, int preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<int, 4> { 7, 5, 3, 3 }); }
double multi_nozzle_top_shell_thickness(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.8, 1.0, 0.8, 0.8 }); }
int multi_nozzle_bottom_shell_layers(double nozzle_diameter, int preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<int, 4> { 5, 3, 3, 3 }); }
double multi_nozzle_bottom_shell_thickness(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.0, 0.0, 0.0, 0.0 }); }
double multi_nozzle_support_z_distance(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.1, 0.2, 0.2, 0.2 }); }
double multi_nozzle_ironing_inset(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.11, 0.21, 0.31, 0.41 }); }
double multi_nozzle_retraction_length(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.4, 0.8, 1.4, 3.0 }); }
// Prime tower. 0.2 mm nozzle uses a 0.4 mm line; 0.4 / 0.6 / 0.8 mm keep 0.8 mm.
double multi_nozzle_prime_tower_line_width(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.4, 0.8, 0.8, 0.8 }); }
// 0 keeps the built-in ramming-width table.
double multi_nozzle_prime_tower_ramming_line_width(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 0.0, 0.0, 0.0, 0.0 }); }
double multi_nozzle_prime_tower_feedrate_factor(double nozzle_diameter, double preset_value)
{ return multi_nozzle_value(nozzle_diameter, preset_value, std::array<double, 4> { 1.0, 1.0, 1.0, 1.0 }); }

MultiNozzleRackSlots build_multi_nozzle_rack_for_filaments(const ConfigBase &printer_config, const std::vector<double> &filament_sizes)
{
    MultiNozzleRackSlots rack;
    const std::vector<NozzleVolumeType> slot_types = get_default_nozzle_volume_slots(printer_config, 0);
    if (slot_types.size() < 2)
        return rack;
    const double primary = primary_nozzle_diameter(printer_config);

    // Most used size first; ties keep the primary size, then the smaller size.
    std::vector<std::pair<double, int>> uses;
    for (double size : filament_sizes) {
        const double d = size > EPSILON ? size : primary;
        auto it = std::find_if(uses.begin(), uses.end(), [d](const auto &u) { return std::abs(u.first - d) < EPSILON; });
        if (it == uses.end())
            uses.emplace_back(d, 1);
        else
            ++it->second;
    }
    std::stable_sort(uses.begin(), uses.end(), [primary](const auto &a, const auto &b) {
        if (a.second != b.second)
            return a.second > b.second;
        const bool a_primary = std::abs(a.first - primary) < EPSILON, b_primary = std::abs(b.first - primary) < EPSILON;
        if (a_primary != b_primary)
            return a_primary;
        return a.first < b.first;
    });
    const double base = uses.empty() ? primary : uses.front().first;

    rack.counts = { int(slot_types.size()) };
    rack.diameters.assign(slot_types.size(), base > EPSILON ? base : primary);
    for (NozzleVolumeType type : slot_types)
        rack.volume_types.emplace_back(int(type));

    // Every filament of another size needs a hotend of its own; the TPU285 slot is reserved for 2.85 mm TPU.
    size_t next_slot = 1;
    for (size_t i = 1; i < uses.size(); ++i)
        for (int n = 0; n < uses[i].second; ++n) {
            while (next_slot < slot_types.size() && slot_types[next_slot] == nvtTPU285)
                ++next_slot;
            if (next_slot >= slot_types.size())
                return rack;
            rack.diameters[next_slot++] = uses[i].first;
        }
    return rack;
}

int get_effective_ams_nozzle_idx(const ConfigBase &config)
{
    // The rack slot reserved for the AMS-fed hotend; -1 when the model has none.
    const auto *ams_idx_opt = dynamic_cast<const ConfigOptionInts *>(config.option("ams_nozzle_idx"));
    const int   ams_idx     = (ams_idx_opt != nullptr && !ams_idx_opt->values.empty()) ? ams_idx_opt->get_at(0) : -1;
    if (ams_idx < 0)
        return -1;
    // Without an AMS connected every hotend, that one included, holds a single filament.
    const auto *ams_count_opt = dynamic_cast<const ConfigOptionStrings *>(config.option("extruder_ams_count"));
    if (ams_count_opt == nullptr)
        return ams_idx;
    for (const auto &extruder : get_extruder_ams_count(ams_count_opt->values))
        for (const auto &slot : extruder)
            if (slot.second > 0)
                return ams_idx;
    return -1;
}

bool is_single_ext_multi_nozzle(const ConfigBase &config)
{
    const auto *hotend_as_extruder = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    if (hotend_as_extruder == nullptr || !hotend_as_extruder->value)
        return false;
    const auto *nozzle_diameters = dynamic_cast<const ConfigOptionVectorBase *>(config.option("nozzle_diameter"));
    if (nozzle_diameters == nullptr || nozzle_diameters->size() != 1)
        return false;
    const auto *max_nozzle_count = config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    return max_nozzle_count != nullptr && !max_nozzle_count->values.empty() && !max_nozzle_count->is_nil(0) &&
           max_nozzle_count->values.front() > 1;
}

bool has_authoritative_per_slot_nozzle_diameters(bool handle_hotend_as_extruder, const std::vector<int> &slot_counts,
                                                 const std::vector<double> &slot_diameters)
{
    if (slot_diameters.empty())
        return false;
    if (handle_hotend_as_extruder)
        return true;
    // A self-consistent per-slot list is authoritative on its own (a dual-extruder machine may carry
    // one diameter per side).
    size_t expected_slot_count = 0;
    for (int count : slot_counts)
        if (count > 0)
            expected_slot_count += size_t(count);
    return expected_slot_count > 0 && slot_diameters.size() == expected_slot_count;
}

// The nozzle sizes the machine offers: per rack slot where that list is authoritative, per extruder otherwise.
// Ported from BambuStudio.
static std::vector<double> configured_nozzle_diameters(const ConfigBase &config)
{
    const auto *per_slot           = config.option<ConfigOptionFloats>("extruder_nozzle_diameter");
    const auto *slot_counts        = config.option<ConfigOptionInts>("extruder_nozzle_count");
    const auto *hotend_as_extruder = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    if (per_slot != nullptr &&
        has_authoritative_per_slot_nozzle_diameters(hotend_as_extruder != nullptr && hotend_as_extruder->value,
                                                    slot_counts != nullptr ? slot_counts->values : std::vector<int>(),
                                                    per_slot->values))
        return per_slot->values;
    if (const auto *diam = dynamic_cast<const ConfigOptionFloats *>(config.option("nozzle_diameter")))
        return diam->values;
    if (const auto *diam = dynamic_cast<const ConfigOptionFloatsNullable *>(config.option("nozzle_diameter")))
        return diam->values;
    return {};
}

// Keeps each chosen nozzle size the printer has a nozzle for and clears the rest, or clears them all while multi
// nozzle diameter mode is off. An entry that lists several sizes ("0.4;0.6") stays only if the printer has each one.
static void clear_chosen_nozzle_sizes_not_offered(const ConfigBase &config, std::vector<std::string> &chosen)
{
    if (!multi_nozzle_diameter_mode_enabled(config)) {
        std::fill(chosen.begin(), chosen.end(), std::string());
        return;
    }
    const std::vector<double> offered = configured_nozzle_diameters(config);
    auto is_offered = [&offered](const std::string &size) {
        const double diameter = size.empty() ? 0. : string_to_double_decimal_point(size);
        return diameter > EPSILON && std::any_of(offered.begin(), offered.end(), [diameter](double nozzle) {
                   return std::abs(nozzle - diameter) <= EPSILON;
               });
    };
    for (std::string &entry : chosen) {
        if (entry.empty())
            continue;
        std::vector<std::string> sizes;
        boost::split(sizes, entry, boost::is_any_of(";"));
        if (!std::all_of(sizes.begin(), sizes.end(), is_offered))
            entry.clear();
    }
}

std::set<NozzleVolumeType> get_extruder_supported_nozzle_volume_types(const DynamicPrintConfig &printer_config, int extruder_id)
{
    std::set<NozzleVolumeType> supported_types;

    auto *variant_list   = printer_config.option<ConfigOptionStrings>("extruder_variant_list");
    auto *extruder_types = printer_config.option<ConfigOptionEnumsGeneric>("extruder_type");
    if (!variant_list || !extruder_types || extruder_id < 0 ||
        extruder_id >= (int) variant_list->values.size() || extruder_id >= (int) extruder_types->values.size())
        return supported_types;

    const ExtruderType extruder_type = ExtruderType(extruder_types->values[extruder_id]);
    for (NozzleVolumeType volume_type : get_valid_nozzle_volume_type()) {
        // An unsupported extruder type yields an empty name, which would match any list.
        const std::string variant = get_extruder_variant_string(extruder_type, volume_type);
        if (!variant.empty() && variant_list->values[extruder_id].find(variant) != std::string::npos)
            supported_types.insert(volume_type);
    }
    return supported_types;
}

std::set<NozzleVolumeType> get_configured_nozzle_volume_types(const ConfigBase &config)
{
    std::set<NozzleVolumeType> types;
    const auto *nozzles = config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    const auto *stats_opt = config.option<ConfigOptionStrings>("extruder_nozzle_stats");
    const auto stats = stats_opt ? get_extruder_nozzle_stats(stats_opt->values) : std::vector<std::map<NozzleVolumeType, int>>{};
    if (!nozzles) return types;
    for (size_t extruder = 0; extruder < nozzles->values.size(); ++extruder) {
        const auto type = static_cast<NozzleVolumeType>(nozzles->values[extruder]);
        if (type != nvtHybrid)
            types.insert(type);
        else if (extruder < stats.size())
            for (const auto &entry : stats[extruder])
                if (entry.second > 0) types.insert(entry.first);
    }
    return types;
}

std::string get_nozzle_volume_type_string(NozzleVolumeType nozzle_volume_type)
{
    if (nozzle_volume_type > nvtMaxNozzleVolumeType) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", unsupported NozzleVolumeType=%1%") % nozzle_volume_type;
        return "";
    }
    return s_keys_names_NozzleVolumeType[nozzle_volume_type];
}

std::vector<std::map<int, int>> get_extruder_ams_count(const std::vector<std::string>& strs)
{
    std::vector<std::map<int, int>> extruder_ams_counts;
    for (const std::string& str : strs) {
        std::map<int, int> ams_count_info;
        if (str.empty()) {
            extruder_ams_counts.emplace_back(ams_count_info);
            continue;
        }
        std::vector<std::string> ams_infos;
        boost::algorithm::split(ams_infos, str, boost::algorithm::is_any_of("|"));
        for (const std::string& ams_info : ams_infos) {
            std::vector<std::string> numbers;
            boost::algorithm::split(numbers, ams_info, boost::algorithm::is_any_of("#"));
            // Every Print::apply() reads this, so a malformed entry is skipped.
            if (numbers.size() != 2)
                continue;
            try {
                ams_count_info.insert(std::make_pair(std::stoi(numbers[0]), std::stoi(numbers[1])));
            } catch (const std::exception &) {
            }
        }
        extruder_ams_counts.emplace_back(ams_count_info);
    }
    return extruder_ams_counts;
}

int get_effective_ams_nozzle_idx(const ConfigBase &config)
{
    // Rack printers only: Orca has no other printer with an AMS-fed nozzle.
    const auto *hotend_as_extruder = config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    if (hotend_as_extruder == nullptr || !hotend_as_extruder->value)
        return -1;
    // Bambu Studio's ams_nozzle_idx printer option: Orca does not define it, every rack profile keeps its default, slot 1.
    const auto *ams_idx_opt = dynamic_cast<const ConfigOptionInts *>(config.option("ams_nozzle_idx"));
    const int   ams_idx     = ams_idx_opt != nullptr && !ams_idx_opt->values.empty() ? ams_idx_opt->values.front() : 0;
    if (ams_idx < 0)
        return -1;
    // An AMS with no nozzle in its slot feeds nothing.
    const auto *nozzle_slot_opt = dynamic_cast<const ConfigOptionInts *>(config.option("extruder_nozzle_slot"));
    if (nozzle_slot_opt != nullptr && !nozzle_slot_opt->values.empty() &&
        std::find(nozzle_slot_opt->values.begin(), nozzle_slot_opt->values.end(), ams_idx) == nozzle_slot_opt->values.end())
        return -1;
    // A printer without an AMS connected has fixed nozzles only.
    const auto *ams_count_opt = dynamic_cast<const ConfigOptionStrings *>(config.option("extruder_ams_count"));
    if (ams_count_opt == nullptr)
        return ams_idx;
    for (const auto &extruder : get_extruder_ams_count(ams_count_opt->values))
        for (const auto &slot : extruder)
            if (slot.second > 0)
                return ams_idx;
    return -1;
}

std::vector<std::string> save_extruder_ams_count_to_string(const std::vector<std::map<int, int>> &extruder_ams_count)
{
    std::vector<std::string> extruder_ams_count_str;
    for (size_t i = 0; i < extruder_ams_count.size(); ++i) {
        std::ostringstream oss;
        const auto &item = extruder_ams_count[i];
        for (auto it = item.begin(); it != item.end(); ++it) {
            oss << it->first << "#" << it->second;
            if (std::next(it) != item.end()) {
                oss << "|";
            }
        }
        extruder_ams_count_str.push_back(oss.str());
    }
    return extruder_ams_count_str;
}

// Maps a full extruder variant string such as "Direct Drive High Flow" to its
// NozzleVolumeType: the extruder-type prefix is stripped, the remainder is trimmed
// and looked up as a volume-type name. Returns nvtHybrid when the string cannot
// be parsed.
NozzleVolumeType convert_to_nvt_type(const std::string &variant_str) {
    const auto &ext_types = ConfigOptionEnum<ExtruderType>::get_enum_names();

    auto trim = [](std::string &s) {
        s.erase(s.find_last_not_of(" \t\r\n") + 1);
        s.erase(0, s.find_first_not_of(" \t\r\n"));
    };

    for (auto ext_type : ext_types) {
        size_t pos = variant_str.find(ext_type);
        if (pos == std::string::npos)
            continue;

        std::string result = variant_str;
        result.erase(pos, ext_type.size());
        trim(result);

        auto iter = s_keys_map_NozzleVolumeType.find(result);
        if (iter != s_keys_map_NozzleVolumeType.end())
            return NozzleVolumeType(iter->second);
    }

    return nvtHybrid;
}

bool multi_nozzle_diameter_mode_enabled(const ConfigOptionResolver &config)
{
    const auto *mode = config.option<ConfigOptionBool>("multi_nozzle_diameter_mode");
    return mode != nullptr && mode->value;
}

const char *project_support_z_distance_key(const std::string &opt_key)
{
    if (opt_key == "support_top_z_distance")
        return project_support_top_z_distance_key;
    if (opt_key == "support_bottom_z_distance")
        return project_support_bottom_z_distance_key;
    return nullptr;
}

double project_support_z_distance(const ConfigOptionResolver &config, const std::string &opt_key)
{
    const char *project_key = project_support_z_distance_key(opt_key);
    const auto *opt         = project_key != nullptr ? config.option<ConfigOptionFloat>(project_key) : nullptr;
    return opt != nullptr && opt->value >= 0. ? opt->value : -1.;
}

namespace {

// One diameter of a rule set in resources/info/multi_nozzle_rules.json.
struct MultiNozzleDiameterRule
{
    double                         diameter = 0.;
    std::map<ExtruderType, double> retraction_length; // per extruder type: a Bowden extruder retracts further
    double                         ironing_inset = 0.;
    int                            wall_loops = 0;
    int                            top_shell_layers = 0;
    double                         top_shell_thickness = 0.;
    int                            bottom_shell_layers = 0;
    double                         bottom_shell_thickness = 0.;
    int                            top_color_penetration_layers = 0;
    int                            bottom_color_penetration_layers = 0;
    double                         support_top_z_distance = 0.;
    double                         support_bottom_z_distance = 0.;
    double                         prime_tower_line_width = 0.;
    double                         prime_tower_ramming_line_width = 0.;
    double                         prime_tower_feedrate_factor = 0.;
};

using MultiNozzleRuleSet = std::vector<MultiNozzleDiameterRule>;

// Keyed by printer_model.
using MultiNozzleRules = std::map<std::string, MultiNozzleRuleSet>;

ExtruderType extruder_type_from_name(const std::string &name)
{
    const t_config_enum_values &names = ConfigOptionEnum<ExtruderType>::get_enum_values();
    const auto                  it    = names.find(name);
    if (it == names.end())
        throw ConfigurationError("multi_nozzle_rules.json: unknown extruder type " + name);
    return ExtruderType(it->second);
}

MultiNozzleDiameterRule parse_diameter_rule(const std::string &diameter, const nlohmann::json &j)
{
    MultiNozzleDiameterRule rule;
    rule.diameter = string_to_double_decimal_point(diameter);
    if (rule.diameter <= 0.)
        throw ConfigurationError("multi_nozzle_rules.json: invalid diameter " + diameter);
    for (const auto &[extruder_type, length] : j.at("retraction_length").items())
        rule.retraction_length[extruder_type_from_name(extruder_type)] = length.get<double>();
    rule.ironing_inset                   = j.at("ironing_inset").get<double>();
    rule.wall_loops                      = j.at("wall_loops").get<int>();
    rule.top_shell_layers                = j.at("top_shell_layers").get<int>();
    rule.top_shell_thickness             = j.at("top_shell_thickness").get<double>();
    rule.bottom_shell_layers             = j.at("bottom_shell_layers").get<int>();
    rule.bottom_shell_thickness          = j.at("bottom_shell_thickness").get<double>();
    rule.top_color_penetration_layers    = j.at("top_color_penetration_layers").get<int>();
    rule.bottom_color_penetration_layers = j.at("bottom_color_penetration_layers").get<int>();
    rule.support_top_z_distance          = j.at("support_top_z_distance").get<double>();
    rule.support_bottom_z_distance       = j.at("support_bottom_z_distance").get<double>();
    rule.prime_tower_line_width          = j.at("prime_tower_line_width").get<double>();
    rule.prime_tower_ramming_line_width  = j.at("prime_tower_ramming_line_width").get<double>();
    rule.prime_tower_feedrate_factor     = j.at("prime_tower_feedrate_factor").get<double>();
    return rule;
}

MultiNozzleRules load_multi_nozzle_rules()
{
    const boost::filesystem::path path = boost::filesystem::path(resources_dir()) / "info" / "multi_nozzle_rules.json";
    boost::nowide::ifstream       in(path.string());
    if (!in.is_open())
        throw ConfigurationError("cannot open " + path.string());
    const nlohmann::json j = nlohmann::json::parse(in);

    MultiNozzleRules rules;
    for (const auto &[printer_model, diameters] : j.at("printer_models").items()) {
        MultiNozzleRuleSet &set = rules[printer_model];
        for (const auto &[diameter, values] : diameters.items())
            set.push_back(parse_diameter_rule(diameter, values));
    }
    BOOST_LOG_TRIVIAL(info) << "multi-nozzle rules loaded for " << rules.size() << " printer models";
    return rules;
}

const MultiNozzleRules &multi_nozzle_rules()
{
    static const MultiNozzleRules rules = load_multi_nozzle_rules();
    return rules;
}

std::string printer_model_of(const ConfigBase &config)
{
    const auto *printer_model = config.option<ConfigOptionString>("printer_model");
    return printer_model == nullptr ? std::string() : printer_model->value;
}

const MultiNozzleRuleSet *find_multi_nozzle_rule_set(const ConfigBase &config)
{
    const MultiNozzleRules &rules = multi_nozzle_rules();
    const auto              it    = rules.find(printer_model_of(config));
    return it == rules.end() ? nullptr : &it->second;
}

// The rule of the config's printer model for nozzle_diameter, or null when the rule set has no entry for that diameter.
const MultiNozzleDiameterRule *find_multi_nozzle_diameter_rule(const ConfigBase &config, double nozzle_diameter)
{
    const MultiNozzleRuleSet *set = find_multi_nozzle_rule_set(config);
    if (set == nullptr)
        throw ConfigurationError("printer model " + printer_model_of(config) + " has no multi-diameter rule set");
    for (const MultiNozzleDiameterRule &rule : *set)
        if (std::abs(nozzle_diameter - rule.diameter) < 1e-3)
            return &rule;
    return nullptr;
}

template<typename T>
T multi_nozzle_value(const ConfigBase &config, double nozzle_diameter, T preset_value, T MultiNozzleDiameterRule::*member)
{
    const MultiNozzleDiameterRule *rule = find_multi_nozzle_diameter_rule(config, nozzle_diameter);
    return rule == nullptr ? preset_value : rule->*member;
}

// Extruder type of a filament row's extruder variant, e.g. "Bowden High Flow" -> etBowden.
ExtruderType extruder_type_of_variant(const std::string &variant)
{
    for (const auto &[name, type] : ConfigOptionEnum<ExtruderType>::get_enum_values())
        if (boost::algorithm::starts_with(variant, name + " "))
            return ExtruderType(type);
    throw ConfigurationError("filament_extruder_variant " + variant + " names no extruder type");
}

} // namespace

double multi_nozzle_retraction_length(const ConfigBase &config, double nozzle_diameter, ExtruderType extruder_type, double preset_value)
{
    const MultiNozzleDiameterRule *rule = find_multi_nozzle_diameter_rule(config, nozzle_diameter);
    if (rule == nullptr)
        return preset_value;
    const auto it = rule->retraction_length.find(extruder_type);
    if (it == rule->retraction_length.end())
        throw ConfigurationError("multi_nozzle_rules.json: no retraction length for extruder type " +
                                 ConfigOptionEnum<ExtruderType>::get_enum_names()[extruder_type] + " of printer model " +
                                 printer_model_of(config));
    return it->second;
}

double multi_nozzle_ironing_inset(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::ironing_inset);
}

int multi_nozzle_wall_loops(const ConfigBase &config, double nozzle_diameter, int preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::wall_loops);
}

int multi_nozzle_top_shell_layers(const ConfigBase &config, double nozzle_diameter, int preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::top_shell_layers);
}

double multi_nozzle_top_shell_thickness(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::top_shell_thickness);
}

int multi_nozzle_bottom_shell_layers(const ConfigBase &config, double nozzle_diameter, int preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::bottom_shell_layers);
}

double multi_nozzle_bottom_shell_thickness(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::bottom_shell_thickness);
}

int multi_nozzle_top_color_penetration_layers(const ConfigBase &config, double nozzle_diameter, int preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::top_color_penetration_layers);
}

int multi_nozzle_bottom_color_penetration_layers(const ConfigBase &config, double nozzle_diameter, int preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::bottom_color_penetration_layers);
}

double multi_nozzle_support_top_z_distance(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::support_top_z_distance);
}

double multi_nozzle_support_bottom_z_distance(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::support_bottom_z_distance);
}

double multi_nozzle_prime_tower_line_width(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::prime_tower_line_width);
}

double multi_nozzle_prime_tower_ramming_line_width(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::prime_tower_ramming_line_width);
}

double multi_nozzle_prime_tower_feedrate_factor(const ConfigBase &config, double nozzle_diameter, double preset_value)
{
    return multi_nozzle_value(config, nozzle_diameter, preset_value, &MultiNozzleDiameterRule::prime_tower_feedrate_factor);
}

bool uses_multi_nozzle_initial_layer_line_width(const ConfigBase &printer_config, bool multi_nozzle_diameter_mode)
{
    const auto *hotend_as_extruder = printer_config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    return multi_nozzle_diameter_mode && supports_multi_nozzle_diameter_mode(printer_config) &&
           hotend_as_extruder != nullptr && hotend_as_extruder->value;
}

double printer_scaling_factor(const ConfigBase &printer_config, double current_scaling_factor)
{
    const auto *hotend_as_extruder = printer_config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    return hotend_as_extruder != nullptr && hotend_as_extruder->value ? SCALING_FACTOR_INTERNAL_LARGE_PRINTER : current_scaling_factor;
}

double layer_grid_nozzle_diameter(const ConfigBase &config)
{
    const double primary = primary_nozzle_diameter(config);
    if (! multi_nozzle_diameter_mode_enabled(config) || primary <= EPSILON)
        return primary;

    // The grid is pinned to the 0.2 nozzle even when the rack does not carry one: a rack without a 0.2 must
    // still slice on the grid the 0.2 would need, or every band count rescales the moment one is mounted.
    return 0.2;
}

int layer_grid_subdivision(const ConfigBase &config)
{
    if (!multi_nozzle_diameter_mode_enabled(config))
        return 1;
    const double primary = primary_nozzle_diameter(config);
    const double anchor  = layer_grid_nozzle_diameter(config);
    if (primary <= EPSILON || anchor <= EPSILON)
        return 1;
    // Integer ratio: a fractional one would leave band_size unable to divide the grid evenly.
    return std::max(1, int(primary / anchor + 0.5));
}

double primary_nozzle_diameter(const ConfigBase &config)
{
    if (const auto *opt = config.option<ConfigOptionString>("printer_variant")) {
        const double variant = string_to_double_decimal_point(opt->value.c_str());
        if (variant > 0.0)
            return variant;
    }
    if (const auto *diam = config.option<ConfigOptionFloats>("nozzle_diameter")) {
        if (!diam->values.empty())
            return diam->values.front();
    }
    return 0.0;
}

bool supports_multi_nozzle_diameter_mode(const ConfigBase &config)
{
    const auto *model = config.option<ConfigOptionString>("printer_model");
    // BS's multi_nozzle_rules.json offers this single-extruder mode on the P3C.
    // H3C and dual-extruder modes require separate engine and GUI handling.
    return model != nullptr && model->value == "Bambu Lab P3C" && is_single_extruder_rack(config);
}

std::string process_nozzle_diameter_mode_tag(const ConfigBase &config)
{
    const auto *tag = config.option<ConfigOptionString>("process_nozzle_diameter_mode");
    return tag != nullptr ? tag->value : std::string();
}

std::string printer_nozzle_diameter_mode_tag(const ConfigBase &config)
{
    const auto *tag = config.option<ConfigOptionString>("printer_nozzle_diameter_mode");
    return tag != nullptr ? tag->value : std::string();
}

std::string validate_multi_nozzle_selections(const ConfigBase &config, const std::vector<unsigned int> &filaments)
{
    if (!multi_nozzle_diameter_mode_enabled(config))
        return {};
    if (!supports_multi_nozzle_diameter_mode(config))
        return L("Multi-diameter mode is only supported on the Bambu Lab P3C.");
    const auto *selected = config.option<ConfigOptionStrings>("filament_diameter_map");
    const auto *volumes = config.option<ConfigOptionInts>("filament_volume_map");
    const auto *diameters = config.option<ConfigOptionFloats>("extruder_nozzle_diameter");
    const auto *types = config.option<ConfigOptionEnumsGeneric>("extruder_nozzle_volume_type");
    const auto *statuses = config.option<ConfigOptionInts>("extruder_nozzle_status");
    const auto *filament_diameters = config.option<ConfigOptionFloats>("filament_diameter");
    for (unsigned int filament : filaments) {
        if (!selected || filament >= selected->size() || !volumes || filament >= volumes->size())
            return L("Select an installed nozzle diameter and flow for every filament in multi-diameter mode.");
        double diameter = 0.;
        try {
            size_t end = 0;
            diameter = string_to_double_decimal_point(selected->values[filament], &end);
            if (end != selected->values[filament].size() || !std::isfinite(diameter)) diameter = 0.;
        } catch (const std::exception &) { diameter = 0.; }
        if (diameter <= 0.)
            return L("Select an installed nozzle diameter and flow for every filament in multi-diameter mode.");
        const auto volume = NozzleVolumeType(volumes->values[filament]);
        if (filament_diameters && filament < filament_diameters->size() &&
            ((filament_diameters->get_at(filament) > 2.5) != (volume == nvtTPU285)))
            return L("The selected nozzle cannot print this filament diameter.");
        bool installed = false;
        if (diameters && types && diameters->size() == types->size() &&
            (!statuses || statuses->size() == diameters->size())) {
            for (size_t i = 0; i < diameters->size(); ++i)
                if (std::abs(diameters->values[i] - diameter) < EPSILON && types->values[i] == volume &&
                    (!statuses || statuses->values[i] == int(NozzleSlotStatus::Normal))) {
                    installed = true;
                    break;
                }
        }
        if (!installed)
            return L("A selected filament nozzle diameter and flow is not installed or is unavailable. Check the nozzle rack.");
    }
    return {};
}

bool is_nozzle_printable_for_filament(NozzleVolumeType machine_nvt, const std::vector<std::string> &filament_variants, bool variants_are_complete)
{
    if (!variants_are_complete) {
        // A custom / third-party filament's variant list may be partial, so ordinary nozzles stay
        // allowed. TPU285 is the dedicated 2.85mm path though: a filament declaring it (copied from a
        // TPU285 base filament) prints only there, and no other filament may use it.
        const bool declares_tpu285 = std::any_of(filament_variants.begin(), filament_variants.end(),
            [](const std::string &variant) { return convert_to_nvt_type(variant) == nvtTPU285; });
        return declares_tpu285 == (machine_nvt == nvtTPU285);
    }

    for (const std::string &variant : filament_variants) {
        if (convert_to_nvt_type(variant) == machine_nvt)
            return true;
    }
    return false;
}

// Parses the extruder_nozzle_stats option: one "|"-separated token list per
// extruder, each token
// "<volume_type_name>#<count>". Empty string => no per-type stats for that extruder.
std::vector<std::map<NozzleVolumeType, int>> get_extruder_nozzle_stats(const std::vector<std::string> &strs)
{
    std::vector<std::map<NozzleVolumeType, int>> extruder_nozzle_counts;
    for (const std::string &str : strs) {
        std::map<NozzleVolumeType, int> nozzle_count_map;
        if (str.empty()) {
            extruder_nozzle_counts.emplace_back(nozzle_count_map);
            continue;
        }
        std::vector<std::string> nozzle_infos;
        boost::algorithm::split(nozzle_infos, str, boost::algorithm::is_any_of("|"));
        for (auto &nozzle_info : nozzle_infos) {
            std::vector<std::string> attr;
            boost::algorithm::split(attr, nozzle_info, boost::algorithm::is_any_of("#"));
            // Guard against malformed device/project data: skip tokens without a "<type>#<count>"
            // shape or with an unknown volume-type key instead of throwing (.at) or reading attr[1]
            // out of bounds. Corrupt tokens are dropped and logged; the rest still parse.
            if (attr.size() < 2) {
                BOOST_LOG_TRIVIAL(warning) << "get_extruder_nozzle_stats: skipping malformed token '" << nozzle_info << "'";
                continue;
            }
            auto it = s_keys_map_NozzleVolumeType.find(attr[0]);
            if (it == s_keys_map_NozzleVolumeType.end()) {
                BOOST_LOG_TRIVIAL(warning) << "get_extruder_nozzle_stats: skipping unknown nozzle volume type '" << attr[0] << "'";
                continue;
            }
            NozzleVolumeType volume_type = NozzleVolumeType(it->second);
            int              nozzle_count = std::atoi(attr[1].c_str());
            nozzle_count_map[volume_type] = nozzle_count;
        }
        extruder_nozzle_counts.emplace_back(nozzle_count_map);
    }
    return extruder_nozzle_counts;
}

std::vector<std::string> save_extruder_nozzle_stats_to_string(const std::vector<std::map<NozzleVolumeType, int>> &extruder_nozzle_stats)
{
    std::vector<std::string> extruder_nozzle_count_str;
    for (size_t idx = 0; idx < extruder_nozzle_stats.size(); ++idx) {
        std::ostringstream oss;
        const auto        &item = extruder_nozzle_stats[idx];
        for (auto it = item.begin(); it != item.end(); ++it) {
            oss << get_nozzle_volume_type_string(it->first) << "#" << it->second;
            if (std::next(it) != item.end())
                oss << "|";
        }
        extruder_nozzle_count_str.emplace_back(oss.str());
    }
    return extruder_nozzle_count_str;
}

static void assign_printer_technology_to_unknown(t_optiondef_map &options, PrinterTechnology printer_technology)
{
    for (std::pair<const t_config_option_key, ConfigOptionDef> &kvp : options)
        if (kvp.second.printer_technology == ptUnknown)
            kvp.second.printer_technology = printer_technology;
}

PrintConfigDef::PrintConfigDef()
{
    this->init_common_params();
    assign_printer_technology_to_unknown(this->options, ptAny);
    this->init_fff_params();
    this->init_extruder_option_keys();
    assign_printer_technology_to_unknown(this->options, ptFFF);
    this->init_sla_params();
    assign_printer_technology_to_unknown(this->options, ptSLA);
}

void PrintConfigDef::init_common_params()
{
    ConfigOptionDef* def;

    def = this->add("printer_technology", coEnum);
    def->label = L("Printer technology");
    //def->tooltip = L("Printer technology.");
    def->enum_keys_map = &ConfigOptionEnum<PrinterTechnology>::get_enum_values();
    def->enum_values.push_back("FFF");
    def->enum_values.push_back("SLA");
    def->set_default_value(new ConfigOptionEnum<PrinterTechnology>(ptFFF));

    def = this->add("printable_area", coPoints);
    def->label = L("Printable area");
    //BBS
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoints{ Vec2d(0, 0), Vec2d(200, 0), Vec2d(200, 200), Vec2d(0, 200) });

    def = this->add("extruder_printable_area", coPointsGroups);
    def->label = L("Extruder printable area");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionPointsGroups{});

    def           = this->add("support_parallel_printheads", coBool);
    def->label    = L("Support parallel printheads");
    def->tooltip  = L("Enable printer settings for machines that can use multiple printheads in parallel.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool{false});

    def           = this->add("parallel_printheads_count", coInt);
    def->label    = L("Parallel printheads count");
    def->tooltip  = L("Set the number of parallel printheads for machines like OrangeStorm Giga printer.");
    def->mode     = comAdvanced;
    def->min      = 1;
    def->max      = 4;
    def->set_default_value(new ConfigOptionInt{1});

    def           = this->add("parallel_printheads_bed_exclude_areas", coStrings);
    def->label    = L("Parallel printheads bed exclude areas");
    def->tooltip  = L("Ordered list of bed exclude areas by parallel printhead count. Item 1 applies to one printhead, item 2 to two printheads, and so on. Leave an item empty for no excluded area.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    //BBS: add "bed_exclude_area"
    def = this->add("bed_exclude_area", coPoints);
    def->label = L("Excluded bed area");
    def->tooltip = L("Unprintable area in XY plane. For example, X1 Series printers use the front left corner to cut filament during filament change. "
        "The area is expressed as a polygon in the format \"XxY, XxY, ...\". It constrains material and model placement, "
        "but allows machine travel. Configure toolhead collision volumes separately for G-code checking and travel avoidance.");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionPoints{ Vec2d(0, 0) });

    def = this->add("bed_exclude_volumes", coString);
    def->label = L("Toolhead collision volumes");
    def->tooltip = L("Collision volumes used for model and generated-material exclusion, G-code checking, and travel avoidance. "
        "Use \"XxY, XxY, ...\" for a full-height polygon or \"ZMIN..ZMAX;XxY, XxY, ...\" for a Z-limited volume. "
        "Separate multiple volumes with \"|\". These volumes are additional to the excluded bed area. "
        "Automatic arrangement conservatively uses the bounding box of a non-convex volume.");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionString());

    def = this->add("bed_exclude_volume_mode", coEnum);
    def->label = L("Collision volume behavior");
    def->tooltip = L("Choose whether all nozzles use the same collision volumes, derive toolhead-relative volumes from each nozzle's XY offset, or configure independent volumes for every extruder. In individual mode, select each extruder on the Extruder page to configure its volumes.");
    def->enum_keys_map = &ConfigOptionEnum<BedExcludeVolumeMode>::get_enum_values();
    def->enum_values = { "shared", "toolhead_offset", "per_extruder" };
    // TRN Collision volume modes: one set for all nozzles, one set moved by each nozzle's XY offset, or one set per extruder.
    def->enum_labels = { L("Shared by all nozzles"), L("Toolhead-relative (nozzle offsets)"), L("Individual per extruder") };
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<BedExcludeVolumeMode>(BedExcludeVolumeMode::Shared));

    def = this->add("extruder_bed_exclude_volumes", coStrings);
    def->label = L("Extruder collision volumes");
    def->tooltip = L("Collision volumes used only by this extruder in individual mode. Use the same polygon and optional Z-range format as the shared collision volumes. Leave empty for no collision volumes on this extruder. Automatic arrangement conservatively uses the bounding box of a non-convex volume.");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionStrings{ "" });

    def = this->add("bed_custom_texture", coString);
    def->label = L("Bed custom texture");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionString());

    def = this->add("bed_custom_model", coString);
    def->label = L("Bed custom model");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionString());

    // The printer asset packs whose files bed_custom_model / bed_custom_texture refer to
    // ("orcacloud-asset/<plugin id>/<file>"), by capability name. Plugin-backed, so the packs land in
    // the printer preset's manifest and a machine without them is offered the install.
    def = this->add("printer_asset_plugins", coStrings);
    def->label = L("Printer asset plugins");
    def->tooltip = L("Resource printer asset plugins whose bed model or texture this printer uses.");
    def->mode = comDevelop;
    def->plugin_type = "resource-printer-asset";
    def->set_default_value(new ConfigOptionStrings());

    // A printer preset's plugin manifest. It is kept apart from the process preset's "plugins": the
    // full print config applies the printer preset last, so a shared key would replace that manifest.
    def = this->add("printer_plugins", coStrings);
    def->label = L("Printer plugins used");
    def->tooltip = L("Plugin capabilities referenced by this printer preset, stored as name;uuid;capability.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("elefant_foot_compensation", coFloat);
    def->label = L("Elephant foot compensation");
    def->category = L("Quality");
    def->tooltip = L("This shrinks the first layer on the build plate to compensate for elephant foot effect.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def           = this->add("elefant_foot_compensation_layers", coInt);
    def->label    = L("Elephant foot compensation layers");
    def->category = L("Quality");
    def->tooltip  = L("The number of layers on which the elephant foot compensation will be active. "
                       "The first layer will be shrunk by the elephant foot compensation value, then "
                       "the next layers will be linearly shrunk less, up to the layer indicated by this value.");
    def->sidetext = L("layers");
    def->min      = 1;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));	

    def           = this->add("elefant_foot_layers_density", coPercent);
    def->label    = L("Elephant foot layers density");
    def->category = L("Quality");
    def->tooltip  = L("Density of internal solid infill for Elephant foot layers compensation.\n"
                      "The initial value for the second layer is set.\n"
                      "Subsequent layers become linearly denser by the height specified in elefant_foot_compensation_layers.");
    def->sidetext = "%";
    def->min      = 50;
    def->max      = 100;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("layer_height", coFloat);
    def->label = L("Layer height");
    def->category = L("Quality");
    def->tooltip = L("This is the height for each layer. Smaller layer heights give greater accuracy but longer printing time.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(INITIAL_LAYER_HEIGHT));

    def = this->add("extruder_layer_height", coFloats);
    def->label = L("Extruder layer height");
    def->category = L("Quality");
    def->tooltip = L("Layer height for each physical extruder. Zero uses the normal layer height. Filaments use the height of their assigned extruder. The first layer uses the initial layer height.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("range_extruder_layer_height", coFloats);
    def->label = L("Extruder layer height override");
    def->category = L("Quality");
    def->tooltip = L("Layer height for this extruder inside the selected height range. Zero inherits the height otherwise used by this extruder.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0.});

    def = this->add("range_height_all_extruders", coBool);
    def->label = L("Use range layer height for all extruders");
    def->category = L("Quality");
    def->tooltip = L("Use the layer height of this range for every extruder unless it has its own override in this range.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    // Resolved from the scalar object setting when building a region for a height range.
    def = this->add("range_base_layer_height", coFloat);
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("printable_height", coFloat);
    def->label = L("Printable height");
    def->tooltip = L("This is the maximum printable height which is limited by the height of the build area.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 214700;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(100.0));

    def           = this->add("extruder_printable_height", coFloats);
    def->label    = L("Extruder printable height");
    def->tooltip  = L("Maximum printable height of this extruder which is limited by mechanism of printer.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    // ORCA: printable_height's maximum, the printer-wide limit this one bounds per extruder.
    def->max      = 214700;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def = this->add("preferred_orientation", coFloat);
    def->label = L("Preferred orientation");
    def->tooltip = L("Automatically orient STL files on the Z axis upon initial import.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->max = 360;
    def->min = -360;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    // Options used by physical printers

    def = this->add("preset_names", coStrings);
    def->label = L("Printer preset names");
    //def->tooltip = L("Names of presets related to the physical printer.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("bbl_use_printhost", coBool);
    def->label = L("Use 3rd-party print host");
    def->tooltip = L("Allow controlling BambuLab's printer through 3rd party print hosts.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("use_3mf", coBool);
    def->label = L("Use 3MF instead of G-code");
    def->tooltip = L("Enable this if the printer accepts a 3MF file as the print job. When enabled, Orca Slicer "
                     "sends the sliced file as a .gcode.3mf, instead of a plain .gcode file.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("printer_agent", coString);
    def->label = L("Printer Agent");
    def->tooltip = L("Select the network agent implementation for printer communication.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    // Plugin-backed (see ConfigOptionDef::is_plugin_backed), but edited through the Choice widget above
    // rather than a plugin_picker field.
    def->plugin_type = "printer-connection";
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("print_host", coString);
    def->label = L("Hostname, IP or URL");
    // The URL is an example of the format to type, not a link, so it stays in the text.
    // xgettext:no-url-check
    def->tooltip = L("Orca Slicer can upload G-code files to a printer host. This field should contain "
        "the hostname, IP address or URL of the printer host instance. "
        "Print host behind HAProxy with basic auth enabled can be accessed by putting the user name and password into the URL "
        "in the following format: https://username:password@your-octopi-address/");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("print_host_webui", coString);
    def->label = L("Device UI");
    def->tooltip = L("Specify the URL of your device user interface if it's not same as print_host.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("printhost_apikey", coString);
    def->label = L("API Key / Password");
    def->tooltip = L("Orca Slicer can upload G-code files to a printer host. This field should contain "
        "the API Key or the password required for authentication.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("flashforge_serial_number", coString);
    def->label = L("Serial Number");
    def->tooltip = L("Flashforge local API requires the printer serial number.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("printhost_port", coString);
    def->label = L("Printer");
    def->tooltip = L("Name of the printer.");
    def->gui_type = ConfigOptionDef::GUIType::select_open;
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("printhost_cafile", coString);
    def->label = L("HTTPS CA File");
    def->tooltip = L("Custom CA certificate file can be specified for HTTPS OctoPrint connections, in crt/pem format. "
        "If left blank, the default OS CA certificate repository is used.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    // Options used by physical printers

    def = this->add("printhost_user", coString);
    def->label = L("User");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    def = this->add("printhost_password", coString);
    def->label = L("Password");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionString());

    // Only available on Windows.
    def = this->add("printhost_ssl_ignore_revoke", coBool);
    def->label = L("Ignore HTTPS certificate revocation checks");
    def->tooltip = L("Ignore HTTPS certificate revocation checks in the case of missing or offline distribution points. One may want to enable this option for self signed certificates if connection fails.");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("preset_names", coStrings);
    def->label = L("Printer preset names");
    def->tooltip = L("Names of presets related to the physical printer.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("printhost_authorization_type", coEnum);
    def->label = L("Authorization Type");
    //def->tooltip = L("");
    def->enum_keys_map = &ConfigOptionEnum<AuthorizationType>::get_enum_values();
    def->enum_values.push_back("key");
    def->enum_values.push_back("user");
    def->enum_labels.push_back(L("API key"));
    def->enum_labels.push_back(L("HTTP digest"));
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionEnum<AuthorizationType>(atKeyPassword));
    
    // temporary workaround for compatibility with older Slicer
    {
        def = this->add("preset_name", coString);
        def->set_default_value(new ConfigOptionString());
    }

    // One key per preset type (Preset::plugin_overrides_key), so the print, printer and filament
    // overrides don't clobber each other when the presets merge into one full config. No handle_legacy
    // migration from the shared "plugin_config_overrides" they replace: it only ever shipped in
    // nightlies. Never a text field — GUIType::plugin_config renders a button opening PluginsConfigDialog.
    for (const char* key : {"print_plugin_config_overrides", "printer_plugin_config_overrides", "filament_plugin_config_overrides"}) {
        def = this->add(key, coString);
        def->label = L("Capabilities");
        def->tooltip = L("Configuration for the plugin capabilities this preset uses, overriding the global "
                         "Capabilities configuration. Stored as a raw JSON array and edited through the dialog "
                         "behind the button, never typed in directly.");
        def->gui_type = ConfigOptionDef::GUIType::plugin_config;
        def->mode = comAdvanced;
        def->cli = ConfigOptionDef::nocli;
        def->set_default_value(new ConfigOptionString(""));
    }
}

void PrintConfigDef::init_fff_params()
{
    ConfigOptionDef* def;

    // Maximum extruder temperature, bumped to 1500 to support printing of glass.
    const int max_temp = 1500;

    def = this->add("reduce_crossing_wall", coBool);
    def->label = L("Avoid crossing walls");
    def->category = L("Quality");
    def->tooltip = L("This detours to avoid traveling across walls, which may cause blobs on the surface.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(INITIAL_REDUCE_CROSSING_WALL));

    def = this->add("max_travel_detour_distance", coFloatOrPercent);
    def->label = L("Avoid crossing walls - Max detour length");
    def->category = L("Quality");
    def->tooltip = L("Maximum detour distance for avoiding crossing wall: The printer won\'t detour if the detour distance is larger than this value. Detour length could be specified either as an absolute value or as percentage (for example 50%) of a direct travel path. A value of 0 will disable this.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max_literal = 1000;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    // BBS
    def = this->add("supertack_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the Cool Plate SuperTack.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 120;
    def->set_default_value(new ConfigOptionInts{35});

    def = this->add("cool_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the Cool Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 35 });

    def = this->add("textured_cool_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the Textured Cool Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 40 });

    def = this->add("eng_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the Engineering Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 45 });

    def = this->add("hot_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the High Temp Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 45 });

    def = this->add("textured_plate_temp", coInts);
    def->label = L("Other layers");
    def->tooltip = L("This is the bed temperature for layers except for the first one. A value of 0 means the filament does not support printing on the Textured PEI Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Bed temperature");
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{45});

    def = this->add("supertack_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the Cool Plate SuperTack.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = 120;
    def->set_default_value(new ConfigOptionInts{ 35 });

    def = this->add("cool_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the Cool Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = 120;
    def->set_default_value(new ConfigOptionInts{ 35 });

    def = this->add("textured_cool_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the Textured Cool Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = 120;
    def->set_default_value(new ConfigOptionInts{ 40 });

    def = this->add("eng_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the Engineering Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 45 });

    def = this->add("hot_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the High Temp Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{ 45 });

    def = this->add("textured_plate_temp_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer bed temperature");
    def->tooltip = L("This is the bed temperature of the first layer. A value of 0 means the filament does not support printing on the Textured PEI Plate.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = 300;
    def->set_default_value(new ConfigOptionInts{45});

    def = this->add("curr_bed_type", coEnum);
    def->label = L("Bed type");
    def->tooltip = L("Plate types supported by the printer");
    def->mode = comSimple;
    def->enum_keys_map = &s_keys_map_BedType;
    // Orca: make sure the order of the values is the same as the BedType enum 
    def->enum_values.emplace_back("Cool Plate");
    def->enum_values.emplace_back("Engineering Plate");
    def->enum_values.emplace_back("High Temp Plate");
    def->enum_values.emplace_back("Textured PEI Plate");
    def->enum_values.emplace_back("Textured Cool Plate");
    def->enum_values.emplace_back("Supertack Plate");
    def->enum_labels.emplace_back(L("Smooth Cool Plate"));
    def->enum_labels.emplace_back(L("Engineering Plate"));
    def->enum_labels.emplace_back(L("Smooth High Temp Plate"));
    def->enum_labels.emplace_back(L("Textured PEI Plate"));
    def->enum_labels.emplace_back(L("Textured Cool Plate"));
    def->enum_labels.emplace_back(L("Cool Plate (SuperTack)"));
    def->set_default_value(new ConfigOptionEnum<BedType>(btPC));

    // Orca: allow profile maker to set default bed type in machine profile
    // This option won't be shown in the UI
    def = this->add("default_bed_type", coString);
    def->label = L("Default bed type");
    def->tooltip = L("Default bed type for the printer (supports both numeric and string format).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    // BBS
    def             = this->add("first_layer_print_sequence", coInts);
    def->label      = L("First layer print sequence");
    def->min        = 0;
    def->max        = 16;
    def->set_default_value(new ConfigOptionInts{0});

    def        = this->add("other_layers_print_sequence", coInts);
    def->label = L("Other layers print sequence");
    def->min   = 0;
    def->max   = 16;
    def->set_default_value(new ConfigOptionInts{0});

    def        = this->add("other_layers_print_sequence_nums", coInt);
    def->label = L("The number of other layers print sequence");
    def->set_default_value(new ConfigOptionInt{0});

    def = this->add("first_layer_sequence_choice", coEnum);
    def->category = L("Quality");
    def->label = L("First layer filament sequence");
    def->enum_keys_map = &ConfigOptionEnum<LayerSeq>::get_enum_values();
    def->enum_values.push_back("Auto");
    def->enum_values.push_back("Customize");
    def->enum_labels.push_back(L("Auto"));
    def->enum_labels.push_back(L("Customize"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<LayerSeq>(flsAuto));

    def = this->add("other_layers_sequence_choice", coEnum);
    def->category = L("Quality");
    def->label = L("Other layers filament sequence");
    def->enum_keys_map = &ConfigOptionEnum<LayerSeq>::get_enum_values();
    def->enum_values.push_back("Auto");
    def->enum_values.push_back("Customize");
    def->enum_labels.push_back(L("Auto"));
    def->enum_labels.push_back(L("Customize"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<LayerSeq>(flsAuto));

    def = this->add("before_layer_change_gcode", coString);
    def->label = L("Before layer change G-code");
    def->tooltip = L("This G-code is inserted at every layer change before the Z lift.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("bottom_shell_layers", coInt);
    def->label = L("Bottom shell layers");
    def->category = L("Strength");
    def->sidetext = L("layers"); // ORCA add side text
    def->tooltip =  L("This is the number of solid layers of bottom shell, including the bottom "
                      "surface layer. When the thickness calculated by this value is thinner "
                      "than bottom shell thickness, the bottom shell layers will be increased.");
    def->full_label = L("Bottom shell layers");
    def->min = 0;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("bottom_shell_thickness", coFloat);
    def->label = L("Bottom shell thickness");
    def->category = L("Strength");
    def->tooltip = L("The number of bottom solid layers is increased when slicing if the thickness calculated by bottom shell layers is thinner than this value. This can avoid having too thin a shell when layer height is small. 0 means that this setting is disabled and the thickness of the bottom shell is determined simply by the number of bottom shell layers.");
    def->full_label = L("Bottom shell thickness");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("bottom_color_penetration_layers", coInt);
    def->label = L("Bottom paint penetration layers");
    def->category = L("Strength");
    def->sidetext = L("layers");
    def->tooltip = L("The number of layers, including the bottom surface layer, that take the color painted on a bottom surface. "
                     "Set to 0 to use the bottom shell layers. A value larger than the bottom shell also colors the sparse "
                     "infill above the painted area.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("range_spiral_mode", coBool);
    def->label = L("Spiral vase");
    def->category = L("Others");
    def->tooltip = L("When enabled on a height range modifier, this Z band is printed in spiral vase mode "
                     "(single continuous wall, no infill or top solid layers). Use with wall loops = 1 and zero infill. "
                     "Global Spiral vase in print settings overrides this. "
                     "Unlike global Spiral vase, there are no solid bottom layers inside the band: spiral slicing starts on the first layer of the modifier. "
                     "Place solid floors and walls in the print settings below the band; the slicer adds top solid layers on the last normal layer before the band.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("range_spiral_mode_smooth", coBool);
    def->label = L("Smooth Spiral");
    def->tooltip = L("Smooth Spiral smooths out X and Y moves as well, "
                     "resulting in no visible seam at all, even in the XY directions on walls that are not vertical.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("range_spiral_max_xy_smoothing", coFloatOrPercent);
    def->label = L("Max XY Smoothing");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Maximum distance to move points in XY to try to achieve a smooth spiral. "
                     "If expressed as a %, it will be computed over nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(200, true));

    def = this->add("range_spiral_starting_flow_ratio", coFloat);
    def->label = L("Spiral starting flow ratio");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Sets the starting flow ratio while transitioning from the last bottom layer to the spiral. "
                    "Normally the spiral transition scales the flow ratio from 0% to 100% during the first loop "
                    "which can in some cases lead to under extrusion at the start of the spiral.");
    def->min = 0;
    def->max = 1;
    def->set_default_value(new ConfigOptionFloat(0));
    def->mode = comAdvanced;

    def = this->add("range_spiral_finishing_flow_ratio", coFloat);
    def->label = L("Spiral finishing flow ratio");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Sets the finishing flow ratio while ending the spiral. "
                    "Normally the spiral transition scales the flow ratio from 100% to 0% during the last loop "
                    "which can in some cases lead to under extrusion at the end of the spiral.");
    def->min = 0;
    def->max = 1;
    def->set_default_value(new ConfigOptionFloat(0));
    def->mode = comAdvanced;

    def = this->add("gap_fill_target", coEnum);
    def->label = L("Apply gap fill");
    def->category = L("Strength");
    def->tooltip = L("Enables gap fill for the selected solid surfaces. The minimum gap length that will be filled can be controlled "
                     "from the filter out tiny gaps option below.\n\n"
                     "Options:\n"
                     "1. Everywhere: Applies gap fill to top, bottom and internal solid surfaces for maximum strength\n"
                     "2. Top and Bottom surfaces: Applies gap fill to top and bottom surfaces only, balancing print speed, "
                     "reducing potential over extrusion in the solid infill and making sure the top and bottom surfaces have "
                     "no pinhole gaps\n"
                     "3. Nowhere: Disables gap fill for all solid infill areas\n\n"
                     "Note that if using the classic perimeter generator, gap fill may also be generated between perimeters, "
                     "if a full width line cannot fit between them. That perimeter gap fill is not controlled by this setting.\n\n"
                     "If you would like all gap fill, including the classic perimeter generated one, removed, "
                     "set the filter out tiny gaps value to a large number, like 999999.\n\n"
                     "However this is not advised, as gap fill between perimeters is contributing to the model's strength. "
                     "For models where excessive gap fill is generated between perimeters, a better option would be to "
                     "switch to the arachne wall generator and use this option to control whether the cosmetic top and "
                     "bottom surface gap fill is generated.");
    def->enum_keys_map = &ConfigOptionEnum<GapFillTarget>::get_enum_values();
    def->enum_values.push_back("everywhere");
    def->enum_values.push_back("topbottom");
    def->enum_values.push_back("nowhere");
    def->enum_labels.push_back(L("Everywhere"));
    def->enum_labels.push_back(L("Top and bottom surfaces"));
    def->enum_labels.push_back(L("Nowhere"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<GapFillTarget>(gftNowhere));

    def = this->add("enable_overhang_bridge_fan", coBools);
    def->label = L("Force cooling for overhangs and bridges");
    def->tooltip = L("Enable this option to allow adjustment of the part cooling fan speed for specifically for overhangs, internal and external "
                     "bridges. Setting the fan speed specifically for these features can improve overall print quality and reduce warping.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBools{ true });

    def = this->add("overhang_fan_speed", coInts);
    def->label = L("Overhangs and external bridges fan speed");
    def->tooltip = L("Use this part cooling fan speed when printing bridges or overhang walls with an overhang threshold that exceeds "
                     "the value set in the 'Overhangs cooling threshold' parameter above. Increasing the cooling specifically for overhangs "
                     "and bridges can improve the overall print quality of these features.\n\n"
                     "Please note, this fan speed is clamped on the lower end by the minimum fan speed threshold set above. It is also adjusted "
                     "upwards up to the maximum fan speed threshold when the minimum layer time threshold is not met.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts { 100 });

    def = this->add("overhang_fan_threshold", coEnums);
    def->label = L("Overhang cooling activation threshold");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("When the overhang exceeds this specified threshold, force the cooling fan to run at the 'Overhang Fan Speed' set below. "
                     "This threshold is expressed as a percentage, indicating the portion of each line's width that is unsupported by the layer "
                     "beneath it. Setting this value to 0% forces the cooling fan to run for all outer walls, regardless of the overhang degree.");
    //def->sidetext = "";
    def->enum_keys_map = &ConfigOptionEnum<OverhangFanThreshold>::get_enum_values();
    def->mode = comAdvanced;
    def->enum_values.emplace_back("0%");
    def->enum_values.emplace_back("10%");
    def->enum_values.emplace_back("25%");
    def->enum_values.emplace_back("50%");
    def->enum_values.emplace_back("75%");
    def->enum_values.emplace_back("95%");
    def->enum_labels.emplace_back("0%");
    def->enum_labels.emplace_back("10%");
    def->enum_labels.emplace_back("25%");
    def->enum_labels.emplace_back("50%");
    def->enum_labels.emplace_back("75%");
    def->enum_labels.emplace_back("95%");
    def->set_default_value(new ConfigOptionEnumsGeneric{ (int)Overhang_threshold_bridge });

    def = this->add("bridge_angle", coFloat);
    def->label = L("External bridge infill direction");
    def->category = L("Strength");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("External Bridging angle override.\n"
        "If left to zero, the bridging angle will be calculated automatically for each specific bridge.\n"
        "Otherwise the provided angle will be used according to:\n"
        " - The absolute coordinates\n"
        " - The absolute coordinates + Model rotation: If Align directions to model is enabled\n"
        " - The optimal automatic angle + this value: If 'Relative Bridge Angle' is enabled\n\n"
        "Use 180° for zero absolute angle.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 180;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));
    
    // ORCA: Internal bridge angle override
    def = this->add("internal_bridge_angle", coFloat);
    def->label = L("Internal bridge infill direction");
    def->category = L("Strength");
    def->tooltip = L("Internal Bridging angle override.\n"
        "If left to zero, the bridging angle will be calculated automatically for each specific bridge.\n"
        "Otherwise the provided angle will be used according to:\n"
        " - The absolute coordinates\n"
        " - The absolute coordinates + Model rotation: If Align directions to model is enabled\n"
        " - The optimal automatic angle + this value: If 'Relative Bridge Angle' is enabled\n\n"
        "Use 180° for zero absolute angle.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 180;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    // ORCA: Relative bridge angle
    def = this->add("relative_bridge_angle", coBool);
    def->label = L("Relative bridge angle");
    def->category = L("Strength");
    def->tooltip = L("When enabled, the bridge angle values are added to the automatically calculated bridge direction instead of overriding it.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("bridge_density", coPercent);
    def->label = L("External bridge density");
    def->category = L("Strength");
    def->tooltip = L("Controls the density (spacing) of external bridge lines.\n"
                     "Theoretically, 100% means a solid bridge, but due to the tendency of bridge extrusions to sag, 100% may not be sufficient.\n\n"
                     "- Higher than 100% density (Recommended Max 125%):\n"
                     "  - Pros: Produces smoother bridge surfaces, as overlapping lines provide additional support during printing.\n"
                     "  - Cons: Can cause overextrusion, which may reduce lower and upper surface quality and increase the risk of warping.\n\n"
                     "- Lower than 100% density (Min 10%):\n"
                     "  - Pros: Can create a string-like first layer. Faster and with better cooling because there is more space for air to circulate around the extruded bridge.\n"
                     "  - Cons: May lead to sagging and poorer surface finish.");
    def->sidetext = "%";
    def->min = 10;
    def->max = 125;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("internal_bridge_density", coPercent);
    def->label = L("Internal bridge density");
    def->category = L("Strength");
    def->tooltip = L("Controls the density (spacing) of internal bridge lines.\n"
                     "Internal bridges act as intermediate support between sparse infill and top solid infill and can strongly affect top surface quality.\n\n"
                     "- Higher than 100% density (Recommended Max 125%):\n"
                     "  - Pros: Improves internal bridge strength and support under top layers, reducing sagging and improving top-surface finish.\n"
                     "  - Cons: Increases material use and print time; excessive density may cause overextrusion and internal stresses.\n\n"
                     "- Lower than 100% density (Min 10%):\n"
                     "  - Pros: Can reduce pillowing and improve cooling (more airflow through the bridge), and may speed up printing.\n"
                     "  - Cons: May reduce internal support, increasing the risk of sagging and top surface defects.\n\n"
                     "This option works particularly well when combined with the second internal bridge over infill option to improve bridging further before solid infill is extruded.");
    def->sidetext = "%";
    def->min = 10;
    def->max = 125;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("bridge_flow", coFloat);
    def->label = L("Bridge flow ratio");
    def->category = L("Quality");
    def->tooltip = L("This value governs the thickness of the external (visible) bridge layer.\n"
                     "Values above 1.0: Increase the amount of material while maintaining line spacing. This can improve line contact and strength.\n"
                     "Values below 1.0: Reduce the amount of material while adjusting line spacing to maintain contact. This can improve sagging.\n\n"
                     "The actual bridge flow used is calculated by multiplying this value with the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2.0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("bridge_line_width", coFloatOrPercent);
    def->label = L("Bridge");
    def->category = L("Quality");
    def->tooltip = L("Line width of the Bridge. If expressed as a %, it will be computed over the nozzle diameter.\n"
                     "Recommended to use with a higher Bridge density or Bridge flow ratio.\n\n"
                     "The maximum value is 100% or the nozzle diameter.\n"
                     "If set to 0, the line width will match the Internal solid infill width, or the nozzle diameter for thick bridges.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 100;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100., true));

    def = this->add("internal_bridge_flow", coFloat);
    def->label = L("Internal bridge flow ratio");
    def->category = L("Quality");
    def->tooltip = L("This value governs the thickness of the internal bridge layer. This is the first layer over sparse infill so increasing it may increase strength and upper layer quality.\n"
                     "Values above 1.0: Increase the amount of material while maintaining line spacing. This can improve line contact and strength.\n"
                     "Values below 1.0: Reduce the amount of material while adjusting line spacing to maintain contact. This can improve sagging.\n\n"
                     "The actual bridge flow used is calculated by multiplying this value with the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2.0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("top_solid_infill_flow_ratio", coFloats);
    def->label = L("Top surface flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for top solid infill. "
                     "You can decrease it slightly to have smooth surface finish.\n\n"
                     "The actual top surface flow used is calculated by multiplying this value with the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{1});

    def = this->add("bottom_solid_infill_flow_ratio", coFloat);
    def->label = L("Bottom surface flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for bottom solid infill.\n\n"
                     "The actual bottom solid infill flow used is calculated by multiplying this value with the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("set_other_flow_ratios", coBool);
    def->label = L("Set other flow ratios");
    def->category = L("Advanced");
    def->tooltip = L("Change flow ratios for other extrusion path types.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("first_layer_flow_ratio", coFloat);
    def->label = L("First layer flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material on the first layer for the extrusion path roles listed in this section.\n\n"
                     "For the first layer, the actual flow ratio for each path role (does not affect brims and skirts) will be multiplied by this value.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("outer_wall_flow_ratio", coFloat);
    def->label = L("Outer wall flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for outer walls.\n\n"
                     "The actual outer wall flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("inner_wall_flow_ratio", coFloat);
    def->label = L("Inner wall flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for inner walls.\n\n"
                     "The actual inner wall flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("overhang_flow_ratio", coFloat);
    def->label = L("Overhang flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for overhangs.\n\n"
                     "The actual overhang flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("sparse_infill_flow_ratio", coFloat);
    def->label = L("Sparse infill flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for sparse infill.\n\n"
                     "The actual sparse infill flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("internal_solid_infill_flow_ratio", coFloat);
    def->label = L("Internal solid infill flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for internal solid infill.\n\n"
                     "The actual internal solid infill flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("gap_fill_flow_ratio", coFloat);
    def->label = L("Gap fill flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for filling the gaps.\n\n"
                     "The actual gap filling flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("support_flow_ratio", coFloat);
    def->label = L("Support flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for support.\n\n"
                     "The actual support flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("support_interface_flow_ratio", coFloat);
    def->label = L("Support interface flow ratio");
    def->category = L("Advanced");
    def->tooltip = L("This factor affects the amount of material for the support interface.\n\n"
                     "The actual support interface flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("precise_outer_wall",coBool);
    def->label = L("Precise wall");
    def->category = L("Quality");
    def->tooltip  = L("Improve shell precision by adjusting outer wall spacing. This also improves layer consistency.\n\nNote: This option "
                       "will be ignored for outer-inner or inner-outer-inner wall sequences.");
    def->set_default_value(new ConfigOptionBool{true});

    def = this->add("only_one_wall_top", coBool);
    def->label = L("Only one wall on top surfaces");
    def->category = L("Quality");
    def->tooltip = L("Use only one wall on flat top surfaces, to give more space to the top infill pattern.");
    def->set_default_value(new ConfigOptionBool(false));

    // the tooltip is copied from SuperStudio
    def = this->add("min_width_top_surface", coFloatOrPercent);
    def->label = L("One wall threshold");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("If a top surface has to be printed and it's partially covered by another layer, it won't be considered at a top layer where its width is below this value."
        " This can be useful to not let the 'one perimeter on top' trigger on surface that should be covered only by perimeters."
        " This value can be a mm or a % of the perimeter extrusion width."
        "\n\nWarning: If enabled, artifacts can be created if you have some thin features on the next layer, like letters. Set this setting to 0 to remove these artifacts.");
    def->sidetext = L("mm or %");
    def->ratio_over = "inner_wall_line_width";
    def->min = 0;
    def->max_literal = 15;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(300, true));

    def = this->add("only_one_wall_first_layer", coBool);
    def->label = L("Only one wall on first layer");
    def->category = L("Quality");
    def->tooltip = L("Use only one wall on first layer, to give more space to the bottom infill pattern.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("only_one_wall_bottom", coBool);
    def->label = L("Only one wall on bottom surfaces");
    def->category = L("Quality");
    def->tooltip = L("Use only one wall on bottom surfaces above the first layer, such as the underside of a part or a ledge printed on "
                     "supports, to give more space to the bottom infill pattern. Overhangs printed without supports lose their inner walls "
                     "too.\n\nBottom surfaces narrower than the one wall threshold keep their walls.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("extra_perimeters_on_overhangs", coBool);
    def->label = L("Extra perimeters on overhangs");
    def->category = L("Quality");
    def->tooltip = L("Create additional perimeter paths over steep overhangs and areas where bridges cannot be anchored.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("overhang_reverse", coBool);
    def->label = L("Reverse on even");
    def->full_label = L("Overhang reversal");
    def->category = L("Quality");
    def->tooltip = L("Extrude perimeters that have a part over an overhang in the reverse direction on even layers. This alternating pattern can drastically improve steep overhangs.\n\nThis setting can also help reduce part warping due to the reduction of stresses in the part walls.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("overhang_reverse_internal_only", coBool);
    def->label = L("Reverse only internal perimeters");
    def->full_label = L("Reverse only internal perimeters");
    def->category = L("Quality");
    def->tooltip = L("Apply the reverse perimeters logic only on internal perimeters.\n\n"
                     "This setting greatly reduces part stresses as they are now distributed in alternating directions. "
                     "This should reduce part warping while also maintaining external wall quality. "
                     "This feature can be very useful for warp prone material, like ABS/ASA, and also for elastic filaments, like TPU and Silk PLA. "
                     "It can also help reduce warping on floating regions over supports.\n\nFor this setting to be the most effective, "
                     "it is recommended to set the Reverse Threshold to 0 so that all internal walls print in alternating directions on even layers irrespective of their overhang degree.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("counterbore_hole_bridging", coEnum);
    def->label = L("Bridge counterbore holes");
    def->category = L("Quality");
    def->tooltip  = L(
        "This option creates bridges for counterbore holes, allowing them to be printed without support. Available modes include:\n"
         "1. None: No bridge is created\n"
         "2. Partially Bridged: Only a part of the unsupported area will be bridged\n"
         "3. Sacrificial Layer: A full sacrificial bridge layer is created");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<CounterboreHoleBridgingOption>::get_enum_values();
    def->enum_values.emplace_back("none");
    def->enum_values.emplace_back("partiallybridge");
    def->enum_values.emplace_back("sacrificiallayer");
    def->enum_labels.emplace_back(L("None"));
    def->enum_labels.emplace_back(L("Partially bridged"));
    def->enum_labels.emplace_back(L("Sacrificial layer"));
    def->set_default_value(new ConfigOptionEnum<CounterboreHoleBridgingOption>(chbNone));

    def = this->add("overhang_reverse_threshold", coFloatOrPercent);
    def->label = L("Reverse threshold");
    def->full_label = L("Overhang reversal threshold");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Number of mm the overhang need to be for the reversal to be considered useful. Can be a % of the perimeter width."
                     "\nValue 0 enables reversal on every even layers regardless."
                     "\nWhen Detect overhang wall is not enabled, this option is ignored and reversal happens on every even layers regardless.");
    def->sidetext = L("mm or %");
    def->ratio_over = "line_width";
    def->min = 0;
    def->max_literal = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    def = this->add("enable_overhang_speed", coBools);
    def->label = L("Slow down for overhangs");
    def->category = L("Speed");
    def->tooltip = L("Enable this option to slow down when printing overhangs. The speeds for different overhang percentages are set below.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionBoolsNullable{ true });
    
    def = this->add("slowdown_for_curled_perimeters", coBools);
    def->label = L("Slow down for curled perimeters");
    def->category = L("Speed");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Enable this option to slow down printing in areas where perimeters may have curled upwards.\n"
                     "For example, additional slowdown will be applied when printing overhangs on sharp corners like the "
                     "front of the Benchy hull, reducing curling which compounds over multiple layers.\n\n"
                     "It is generally recommended to have this option switched on unless your printer cooling is powerful enough or the "
                     "print speed is slow enough that perimeter curling does not happen.\n"
                     "If printing with a high external perimeter speed, this parameter may introduce wall artifacts when slowing down, "
                     "due to the potentially large variance in print speeds causing the extruder to be unable to keep up with the requested flow change.\n"
                     "Root cause of these artifacts is most likely PA tuning being slightly off, especially when combined "
                     "with a high PA smooth time.\n\n"
                     "Recommendations when enabling this option:\n"
                     "1. Reduce Pressure Advance smooth time to 0.015 - 0.02 so the extruder reacts quickly to the speed changes.\n"
                     "2. Increase the minimum print speeds to limit the magnitude of the slowdown and reduce the variance between fast and slow segments.\n"
                     "3. If artifacts still appear, enable Extrusion Rate Smoothing (ERS) to further smooth the flow transitions.\n\n"
                     "Note: When this option is enabled, overhang perimeters are treated like overhangs, meaning the overhang speed is "
                     "applied even if the overhanging perimeter is part of a bridge.\n"
                     "For example, when the perimeters are 100% overhanging, with no wall supporting them from underneath, the 75–100% overhang speed will be applied, limited by the bridge speed.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionBoolsNullable{ false });

    def = this->add("allow_overhang_speedup", coBools);
    def->label = L("Allow overhang speeds above wall speed");
    def->category = L("Speed");
    def->tooltip = L("Print overhanging outer and inner walls faster when their overhang speed is set above the wall speed, "
                     "up to the maximum volumetric speed of the filament. When disabled, overhang speeds never make a wall "
                     "print faster than it would without the overhang.\n"
                     "Bridges, overhang walls, fully unsupported walls, scarf seams and walls whose speed other settings change, "
                     "such as small perimeters or resonance avoidance, are never sped up.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionBoolsNullable{ false });

    def = this->add("overhang_0_4_speed", coFloatsOrPercents);
    // TRN Overhang speed setting: the range of the wall line width that is unsupported.
    def->label = L(u8"0–10%");
    def->category = L("Speed");
    def->full_label = L(u8"0–10%");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Target speed when 10% of the wall line width is unsupported. Overhangs up to the Resolution "
                     "plus 0.0025 mm count as slicing inaccuracy and keep the actual wall speed. With the Arachne "
                     "wall generator, the Maximum wall deviation replaces the Resolution if it is larger. From there "
                     "to 10%, speed is linearly interpolated from the actual wall speed to this value. If the "
                     "inaccuracy reaches 10%, the speed changes to this value at 10%. "
                     "A value of 0 disables this initial interpolation. "
                     "Values in % are relative to the reference wall speed. Targets above it print faster only with "
                     "Allow overhang speeds above wall speed enabled, subject to volumetric flow, cooling and "
                     "curled-perimeter slowdown.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(0, false)});

    def = this->add("overhang_1_4_speed", coFloatsOrPercents);
    // TRN Overhang speed setting: the range of the wall line width that is unsupported.
    def->label = L(u8"10–25%");
    def->category = L("Speed");
    def->full_label = L(u8"10–25%");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Target speed when 25% of the wall line width is unsupported. Between 10% and 25%, "
                     "speed is linearly interpolated from the preceding control point to this value. "
                     "A value of 0 uses the wall speed at this control point, subject to existing speed limits. "
                     "Adjacent targets can still change the speed between control points. "
                     "Values in % are relative to the reference wall speed. Targets above it print faster only with "
                     "Allow overhang speeds above wall speed enabled, subject to volumetric flow, cooling and "
                     "curled-perimeter slowdown.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(0, false)});

    def = this->add("overhang_2_4_speed", coFloatsOrPercents);
    // TRN Overhang speed setting: the range of the wall line width that is unsupported.
    def->label = L(u8"25–50%");
    def->category = L("Speed");
    def->full_label = L(u8"25–50%");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Target speed when 50% of the wall line width is unsupported. Between 25% and 50%, "
                     "speed is linearly interpolated from the preceding control point to this value. "
                     "A value of 0 uses the wall speed at this control point, subject to existing speed limits. "
                     "Adjacent targets can still change the speed between control points. "
                     "Values in % are relative to the reference wall speed. Targets above it print faster only with "
                     "Allow overhang speeds above wall speed enabled, subject to volumetric flow, cooling and "
                     "curled-perimeter slowdown.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(0, false)});

    def = this->add("overhang_3_4_speed", coFloatsOrPercents);
    // TRN Overhang speed setting: the range of the wall line width that is unsupported.
    def->label = L(u8"50–75%");
    def->category = L("Speed");
    def->full_label = L(u8"50–75%");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Target speed when 75% of the wall line width is unsupported. Between 50% and 75%, "
                     "speed is linearly interpolated from the preceding control point to this value. "
                     "A value of 0 uses the wall speed at this control point, subject to existing speed limits. "
                     "Adjacent targets can still change the speed between control points. "
                     "Values in % are relative to the reference wall speed. Targets above it print faster only with "
                     "Allow overhang speeds above wall speed enabled, subject to volumetric flow, cooling and "
                     "curled-perimeter slowdown.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(0, false)});

    def = this->add("overhang_4_4_speed", coFloatsOrPercents);
    // TRN Overhang speed setting: the range of the wall line width that is unsupported.
    def->label = L(u8"75–100%");
    def->category = L("Speed");
    def->full_label = L(u8"75–100%");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Target speed when 87% of the wall line width is unsupported. Between 75% and 87%, "
                     "speed is linearly interpolated from the preceding control point to this value. "
                     "With Slow down for curled perimeters disabled, speed is interpolated from this value at 87% "
                     "to the external bridge speed at 100%; the bridge target is limited to the original path speed. "
                     "With it enabled, this value is used throughout the 87% to 100% range, except that a value above "
                     "the wall speed falls back to the original path speed at 100%. "
                     "A value of 0 uses the wall speed at this control point, subject to existing speed limits. "
                     "Adjacent targets can still change the speed between control points. "
                     "Values in % are relative to the reference wall speed. Targets above it print faster only with "
                     "Allow overhang speeds above wall speed enabled, subject to volumetric flow, cooling and "
                     "curled-perimeter slowdown.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(0, false)});

    def = this->add("bridge_speed", coFloats);
    def->label = L("External");
    def->category = L("Speed");
    def->tooltip = L("Speed of the externally visible bridge extrusions.\n\n"
                     "In addition, if Slow down for curled perimeters is disabled, "
                     "it will be the print speed of overhang walls that are supported by less than 13%, "
                     "whether they are part of a bridge or an overhang.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\" and \"Max external volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{25});

    def = this->add("internal_bridge_speed", coFloatsOrPercents);
    def->label = L("Internal");
    def->category = L("Speed");
    def->tooltip = L("Speed of internal bridges. If the value is expressed as a percentage, it will be calculated based on the bridge_speed.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "bridge_speed";
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(150, true)});

    def = this->add("wave_bridge_speed", coFloatsOrPercents);
    def->label = L("Wave bridge");
    def->category = L("Speed");
    def->tooltip = L("Speed of the external bridges printed as waves. If expressed as a percentage, it will be calculated on the external bridge speed.\n"
                     "Each line of a wave has to cool before the next one holds on to it, so waves may need a very low speed.\n\n"
                     "The resulting speed is limited by the filament's \"Max volumetric speed\" and \"Max external volumetric speed\".");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "bridge_speed";
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(7, false)});

    def = this->add("brim_width", coFloat);
    def->label = L("Brim width");
    def->category = L("Support");
    def->tooltip = L("This is the distance from the model to the outermost brim line.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("leading_brim_length", coFloat);
    def->label = L("Leading brim length");
    def->category = L("Support");
    def->tooltip = L("Belt printers only. Extends the brim AHEAD of the object along the belt, on "
                     "every downhill-facing edge of its contact area - both the object's first "
                     "contact with the belt and any island that lands later. This apron is laid "
                     "onto the belt before the object reaches it, so the leading edge has "
                     "something already stuck down to hold on to.\n\n"
                     "Measured on the belt surface, and added on top of Brim width: the brim "
                     "reaches Brim-object gap + Leading brim length + Brim width ahead of the "
                     "object. Set Brim-object gap to 0, or the apron will not touch the object it "
                     "is meant to anchor.\n\n"
                     "On a tilted belt each layer lays one strip of the brim, so the thickness of "
                     "the resulting brim sheet is set by flow rather than by layer height. Use "
                     "Brim flow ratio to tune it.\n\n"
                     "Set to 0 to disable.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("extra_brim_width", coFloat);
    def->label = L("Extra brim width");
    def->category = L("Support");
    def->tooltip = L("Belt printers only. Widens the brim SIDEWAYS, across the belt, without "
                     "extending it further ahead of or behind the object. Use it when a part needs "
                     "more grip along its length than Brim width alone gives.\n\n"
                     "Measured on the belt surface, and added on top of Brim width: the brim "
                     "reaches Brim-object gap + Brim width + Extra brim width to either side of "
                     "the object. To extend the brim ahead of the object instead, use Leading brim "
                     "length.\n\n"
                     "Set to 0 to disable.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("brim_type", coEnum);
    def->label = L("Brim type");
    def->category = L("Support");
    def->tooltip = L("This controls the generation of the brim at outer and/or inner side of models. "
                     "Auto means the brim width is analyzed and calculated automatically.");
    def->enum_keys_map = &ConfigOptionEnum<BrimType>::get_enum_values();
    def->enum_values.emplace_back("auto_brim");
    def->enum_values.emplace_back("brim_ears");
    def->enum_values.emplace_back("painted");
    def->enum_values.emplace_back("outer_only");
    def->enum_values.emplace_back("inner_only");
    def->enum_values.emplace_back("outer_and_inner");
    def->enum_values.emplace_back("no_brim");
    def->enum_values.emplace_back("leading_edge_only");
    def->enum_labels.emplace_back(L("Auto"));
    def->enum_labels.emplace_back(L("Mouse ear"));
    def->enum_labels.emplace_back(L("Painted"));
    def->enum_labels.emplace_back(L("Outer brim only"));
    def->enum_labels.emplace_back(L("Inner brim only"));
    def->enum_labels.emplace_back(L("Outer and inner brim"));
    def->enum_labels.emplace_back(L("No-brim"));
    def->enum_labels.emplace_back(L("Leading edge only"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<BrimType>(btAutoBrim));

    def = this->add("brim_object_gap", coFloat);
    def->label = L("Brim-object gap");
    def->category = L("Support");
    def->tooltip = L("This creates a gap between the innermost brim line and the object and can make the brim easier to remove.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("brim_flow_ratio", coFloat);
    def->label = L("Brim flow ratio");
    def->category = L("Support");
    def->tooltip = L("This factor affects the amount of material for brims.\n\n"
                     "The actual brim flow used is calculated by multiplying this value by the filament flow ratio, and if set, the object's flow ratio.\n\n"
                     "Note: The resulting value will not be affected by the first-layer flow ratio.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("brim_use_efc_outline", coBool);
    def->label = L("Brim follows compensated outline");
    def->category = L("Support");
    def->tooltip = L("When enabled, the brim is aligned with the first-layer perimeter geometry after Elephant Foot Compensation is applied.\nThis option is intended for cases where Elephant Foot Compensation significantly alters the first-layer footprint.\n\nIf your current setup already works well, enabling it may be unnecessary and can cause the brim to fuse with upper layers.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("combine_brims", coBool);
    def->label = L("Combine brims");
    def->category = L("Support");
    def->tooltip  = L("Combine multiple brims into one when they are close to each other. This can improve brim adhesion.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("brim_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Brim");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print the brim.\n\"Default\" prints it with the first filament that prints the object on the first layer.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("brim_ears", coBool);
    def->label = L("Brim ears");
    def->category = L("Support");
    def->tooltip = L("Only draw brim over the sharp edges of the model.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("brim_ears_max_angle", coFloat);
    def->label = L("Brim ear max angle");
    def->category = L("Support");
    def->tooltip = L("Maximum angle to let a brim ear appear.\n"
                     "If set to 0, no brim will be created.\n"
                     "If set to ~180, brim will be created on everything but straight sections.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 180;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(125));

    def = this->add("brim_ears_detection_length", coFloat);
    def->label = L("Brim ear detection radius");
    def->category = L("Support");
    def->tooltip = L("The direction change at a corner is measured over a window of this length along the outline.\n"
                     "The window grows while the outline keeps curving, so a rounded corner counts as one corner "
                     "once its whole turn is seen.\n"
                     "0 to measure the angle at every vertex without smoothing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("brim_ears_outer_only", coBool);
    def->label = L("Brim ears outer only");
    def->category = L("Support");
    def->tooltip = L("Generate mouse ears only on the outer contour of the model, excluding holes and enclosed sections.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("compatible_printers", coStrings);
    def->label = L("Select printers");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    //BBS.
    def        = this->add("upward_compatible_machine", coStrings);
    def->label = L("upward compatible machine");
    def->mode  = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());
    def->cli   = ConfigOptionDef::nocli;

    def = this->add("compatible_printers_condition", coString);
    def->label = L("Condition");
    def->tooltip = L("A Boolean expression using the configuration values of an active printer profile. If this expression evaluates to true, this profile is considered compatible with the active printer profile.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("compatible_prints", coStrings);
    def->label = L("Select profiles");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("compatible_prints_condition", coString);
    def->label = L("Condition");
    def->tooltip = L("A Boolean expression using the configuration values of an active print profile. If this expression evaluates to true, this profile is considered compatible with the active print profile.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    // The following value is to be stored into the project file (AMF, 3MF, Config ...)
    // and it contains a sum of "compatible_printers_condition" values over the print and filament profiles.
    def = this->add("compatible_machine_expression_group", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;
    def = this->add("compatible_process_expression_group", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    //BBS: add logic for checking between different system presets
    def = this->add("different_settings_to_system", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("print_compatible_printers", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("print_sequence", coEnum);
    def->label = L("Print sequence");
    def->tooltip = L("This determines the print sequence, allowing you to print layer-by-layer or object-by-object.");
    def->enum_keys_map = &ConfigOptionEnum<PrintSequence>::get_enum_values();
    def->enum_values.push_back("by layer");
    def->enum_values.push_back("by object");
    def->enum_labels.push_back(L("By layer"));
    def->enum_labels.push_back(L("By object"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<PrintSequence>(PrintSequence::ByLayer));

    def = this->add("print_order", coEnum);
    def->label = L("Intra-layer order");
    def->tooltip = L("Order in which object instances are visited within a single layer, which controls how much "
                     "travel is spent moving between them.\n\n"
                     "Default: nearest-neighbor chaining, refined with 2-opt and crossing removal. A good general "
                     "choice.\n"
                     "As object list: instances are printed in the same order as the object list, without any path "
                     "optimization. Use it when you need a predictable, manually controlled order.\n"
                     "Best of all (shortest path): every strategy is evaluated and the shortest one is used. The "
                     "object instance order is decided once for the whole print, while the ordering of individual "
                     "islands is decided per layer, so different layers may end up using different strategies. "
                     "Slightly slower to slice.\n"
                     "Snake: serpentine row-by-row traversal, refined with 2-opt. Well suited to regular grids of "
                     "many small parts.\n\n"
                     "With multiple filaments or tools in the same layer, minimizing tool changes takes priority: "
                     "objects are grouped by filament first and this setting only orders the instances within each "
                     "filament group, so the overall sequence may not look like the shortest path across the plate.");
    def->enum_keys_map = &ConfigOptionEnum<PrintOrder>::get_enum_values();
    def->enum_values.push_back("default");
    def->enum_values.push_back("as_obj_list");
    def->enum_values.push_back("best_of");
    def->enum_values.push_back("snake");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("As object list"));
    def->enum_labels.push_back(L("Best of all (shortest path)"));
    def->enum_labels.push_back(L("Snake"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<PrintOrder>(PrintOrder::Default));

    def = this->add("slow_down_for_layer_cooling", coBools);
    def->label = L("Slow printing down for better layer cooling");
    def->tooltip = L("Enable this option to slow printing speed down to ensure that the final layer time is not shorter than the layer time threshold in \"Max fan speed threshold\", so that the layer can be cooled for a longer time. This can improve the quality for small details.");
    def->set_default_value(new ConfigOptionBools { true });

    def = this->add("default_acceleration", coFloats);
    def->label = L("Normal printing");
    def->category = L("Speed");
    def->tooltip = L("This is the default acceleration for both normal printing and travel after the first layer.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{500.0});

    def           = this->add("travel_acceleration", coFloats);
    def->label = L("Travel");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of travel moves.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{10000.0});

    def = this->add("initial_layer_travel_acceleration", coFloatsOrPercents);
    def->label = L("First layer travel");
    def->tooltip = L("Travel acceleration of first layer.\nThe percentage value is relative to Travel Acceleration.");
    def->sidetext = L(u8"mm/s² or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->ratio_over = "travel_acceleration";
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("bridge_acceleration", coFloatsOrPercents);
    def->label = L("Bridge");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of bridges. If the value is expressed as a percentage (e.g. 50%), it will be calculated based on the outer wall acceleration.");
    def->sidetext = L(u8"mm/s² or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->ratio_over = "outer_wall_acceleration";
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50,true)});

    def = this->add("default_filament_profile", coStrings);
    def->label = L("Default filament profile");
    def->tooltip = L("Default filament profile when switching to this machine profile.");
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("default_print_profile", coString);
    def->label = L("Default process profile");
    def->tooltip = L("Default process profile when switching to this machine profile.");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("activate_air_filtration",coBools);
    def->label = L("Activate air filtration");
    def->tooltip = L("Activate for better air filtration.\nG-code command: M106 P3 S(0-255)");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBools{false});
    

    def = this->add("activate_air_filtration_during_print", coBools);
    def->full_label = L("During print");
    def->tooltip=L("Enable this to override the fan speed set in custom G-code during print.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBools{true});

    def = this->add("activate_air_filtration_on_completion", coBools);
    def->full_label = L("On completion");
    def->tooltip=L("Enable this to override the fan speed set in custom G-code after print completion.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBools{true});

    def = this->add("during_print_exhaust_fan_speed", coInts);
    def->label   = L("Fan speed");
    def->tooltip=L("Speed of exhaust fan during printing. This speed will override the speed in filament custom G-code.");
    def->sidetext = "%";
    def->min=0;
    def->max=100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts{60});

    def = this->add("complete_print_exhaust_fan_speed", coInts);
    def->label = L("Fan speed");
    def->tooltip=L("Speed of exhaust fan after printing completes.");
    def->sidetext = "%";
    def->min=0;
    def->max=100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts{80});

    def = this->add("close_fan_the_first_x_layers", coInts);
    def->label = L("No cooling for the first");
    def->tooltip = L("Turn off all cooling fans for the first few layers. "
                     "This can be used to improve build plate adhesion.");
    def->sidetext = L("layers");
    def->min = 0;
    def->max = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts { 1 });

    def = this->add("bridge_no_support", coBool);
    def->label = L("Don't support bridges");
    def->category = L("Support");
    def->tooltip = L("This disables supporting bridges, which decreases the amount of support required. Bridges can usually be printed directly without support over a reasonable distance.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("thick_bridges", coBool);
    def->label = L("Thick external bridges");
    def->category = L("Quality");
    def->tooltip = L("If enabled, bridge extrusion uses a line height equal to the nozzle diameter.\n"
                     "This increases bridge strength and reliability, allowing longer spans, but may worsen appearance.\n"
                     "If disabled, bridges may look better but are generally reliable only for shorter spans.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("thick_internal_bridges", coBool);
    def->label = L("Thick internal bridges");
    def->category = L("Quality");
    def->tooltip  = L("If enabled, internal bridge extrusion uses a line height equal to the nozzle diameter.\n"
                       "This increases internal bridge strength and reliability when printed over sparse infill, but may worsen appearance.\n"
                       "If disabled, internal bridges may look better but can be less reliable over sparse infill.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));
    
    def = this->add("enable_extra_bridge_layer", coEnum);
    def->label = L("Extra bridge layers (beta)");
    def->category = L("Quality");
    def->tooltip = L("This option enables the generation of an extra bridge layer over internal and/or external bridges.\n\n"
                     "Extra bridge layers help improve bridge appearance and reliability, as the solid infill is better supported. "
                     "This is especially useful in fast printers, where the bridge and solid infill speeds vary greatly. "
                     "The extra bridge layer results in reduced pillowing on top surfaces, as well as reduced separation of the external bridge layer from its surrounding perimeters.\n\n"
                     "It is generally recommended to set this to at least 'External bridge only', unless specific issues with the sliced model are found.\n\n"
                     "Options:\n"
                     "1. Disabled - does not generate second bridge layers. This is the default and is set for compatibility purposes\n"
                     "2. External bridge only - generates second bridge layers for external-facing bridges only. Please note that small bridges that are shorter "
                     "or narrower than the set number of perimeters will be skipped as they would not benefit from a second bridge layer. If generated, "
                     "the second bridge layer will be extruded parallel to the first bridge layer to reinforce the bridge strength\n"
                     "3. Internal bridge only - generates second bridge layers for internal bridges over sparse infill only. "
                     "Please note that the internal bridges count towards the top shell layer count of your model. "
                     "The second internal bridge layer will be extruded as close to perpendicular to the first as possible. "
                     "If multiple regions in the same island, with varying bridge angles are present, the last region of that island will be selected as the angle reference\n"
                     "4. Apply to all - generates second bridge layers for both internal and external-facing bridges\n");

    def->enum_keys_map = &ConfigOptionEnum<EnableExtraBridgeLayer>::get_enum_values();
    def->enum_values.push_back("disabled");
    def->enum_values.push_back("external_bridge_only");
    def->enum_values.push_back("internal_bridge_only");
    def->enum_values.push_back("apply_to_all");
    def->enum_labels.push_back(L("Disabled"));
    def->enum_labels.push_back(L("External bridge only"));
    def->enum_labels.push_back(L("Internal bridge only"));
    def->enum_labels.push_back(L("Apply to all"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<EnableExtraBridgeLayer>(eblDisabled));

    def = this->add("dont_filter_internal_bridges", coEnum);
    def->label = L("Filter out small internal bridges");
    def->category = L("Quality");
    def->tooltip = L("This option can help reduce pillowing on top surfaces in heavily slanted or curved models.\n"
                     "By default, small internal bridges are filtered out and the internal solid infill is printed "
                     "directly over the sparse infill. This works well in most cases, speeding up printing without "
                     "too much compromise on top surface quality.\n"
                     "However, in heavily slanted or curved models, especially where too low a sparse infill density "
                     "is used, this may result in curling of the unsupported solid infill, causing pillowing.\n"
                     "Enabling limited filtering or no filtering will print internal bridge layer over slightly "
                     "unsupported internal solid infill. The options below control the sensitivity of the filtering, "
                     "i.e. they control where internal bridges are created:\n"
                     "1. Filter - enables this option. This is the default behavior and works well in most cases\n"
                     "2. Limited filtering - creates internal bridges on heavily slanted surfaces while avoiding "
                     "unnecessary bridges. This works well for most difficult models\n"
                     "3. No filtering - creates internal bridges on every potential internal overhang. This option is "
                     "useful for heavily slanted top surface models; however, in most cases, it creates too many "
                     "unnecessary bridges.");
    def->enum_keys_map = &ConfigOptionEnum<InternalBridgeFilter>::get_enum_values();
    def->enum_values.push_back("disabled");
    def->enum_values.push_back("limited");
    def->enum_values.push_back("nofilter");
    def->enum_labels.push_back(L("Filter"));
    def->enum_labels.push_back(L("Limited filtering"));
    def->enum_labels.push_back(L("No filtering"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InternalBridgeFilter>(ibfDisabled));


    def = this->add("max_bridge_length", coFloat);
    def->label = L("Max bridge length");
    def->category = L("Support");
    def->tooltip = L("This is the maximum length of bridges that don\'t need support. Set it to 0 if you want all bridges to be supported, and set it to a very large value if you don\'t want any bridges to be supported.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(10));

    def = this->add("machine_end_gcode", coString);
    def->label = L("End G-code");
    def->tooltip = L("Add end G-code when finishing the entire print.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("M104 S0 ; turn off temperature\nG28 X0  ; home X axis\nM84     ; disable motors\n"));

    def             = this->add("printing_by_object_gcode", coString);
    def->label      = L("Between Object G-code");
    def->tooltip    = L("Insert G-code between objects. This parameter will only come into effect when you print your models object by object.");
    def->multiline  = true;
    def->full_width = true;
    def->height     = 12;
    def->mode       = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("filament_end_gcode", coStrings);
    def->label = L("End G-code");
    def->tooltip = L("Add end G-code when finishing the printing of this filament.");
    def->multiline = true;
    def->full_width = true;
    def->height = 120;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings { " " });

    def = this->add("ensure_vertical_shell_thickness", coEnum);
    def->label = L("Ensure vertical shell thickness");
    def->category = L("Strength");
    def->tooltip  = L(
        "Add solid infill near sloping surfaces to guarantee the vertical shell thickness (top+bottom solid layers)\nNone: No solid infill "
         "will be added anywhere. Caution: Use this option carefully if your model has sloped surfaces\nCritical Only: Avoid adding solid infill for walls\nModerate: Add solid infill for heavily "
         "sloping surfaces only\nAll: Add solid infill for all suitable sloping surfaces\nDefault value is All.");
    def->enum_keys_map = &ConfigOptionEnum<EnsureVerticalShellThickness>::get_enum_values();
    def->enum_values.push_back("none");
    def->enum_values.push_back("ensure_critical_only");
    def->enum_values.push_back("ensure_moderate");
    def->enum_values.push_back("ensure_all");
    def->enum_labels.push_back(L("None"));
    def->enum_labels.push_back(L("Critical Only"));
    def->enum_labels.push_back(L("Moderate"));
    def->enum_labels.push_back(L("All"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<EnsureVerticalShellThickness>(EnsureVerticalShellThickness::evstAll));
    
    auto def_top_fill_pattern = def = this->add("top_surface_pattern", coEnum);
    def->label = L("Top surface pattern");
    def->category = L("Strength");
    def->tooltip = L("This is the line pattern for top surface infill.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values.push_back("monotonic");
    def->enum_values.push_back("monotonicline");
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("alignedrectilinear");
    def->enum_values.push_back("concentric");
    def->enum_values.push_back("contourconcentric");
    def->enum_values.push_back("spiralinset");
    def->enum_values.push_back("hilbertcurve");
    def->enum_values.push_back("archimedeanchords");
    def->enum_values.push_back("octagramspiral");
    def->enum_labels.push_back(L("Monotonic"));
    def->enum_labels.push_back(L("Monotonic line"));
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Aligned Rectilinear"));
    def->enum_labels.push_back(L("Concentric"));
    def->enum_labels.push_back(L("Contour Concentric"));
    def->enum_labels.push_back(L("Spiral Inset"));
    def->enum_labels.push_back(L("Hilbert Curve"));
    def->enum_labels.push_back(L("Archimedean Chords"));
    def->enum_labels.push_back(L("Octagram Spiral"));
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipMonotonicLine));

    def = this->add("top_surface_density", coPercent);
    def->label = L("Top surface density");
    def->category = L("Strength");
    def->tooltip = L("Density of top surface layer. A value of 100% creates a fully solid, smooth top layer. "
                     "Reducing this value results in a textured top surface, according to the chosen top surface pattern. "
                     "A value of 0% will result in only the walls on the top layer being created. "
                     "Intended for aesthetic or functional purposes, not to fix issues such as over-extrusion.");
    def->sidetext = ("%");
    def->min = 0;
    def->max = 100;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("top_surface_expansion", coFloat);
    def->label = L("Top surface expansion");
    def->category = L("Strength");
    def->tooltip = L("Expands the top surfaces by this distance to connect distinct top surfaces and fill gaps.\n"
                     "Useful for cases where the top surface is interrupted by a raised feature, such as text on a plane. "
                     "Expanding it removes the holes beneath these features and creates a continuous path with a better finish for printing on top. "
                     "The expansion is applied to the original top surface, before any other processing such as bridging or overhang detection.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("top_surface_expansion_margin", coFloat);
    def->label = L("Top expansion wall margin");
    def->category = L("Strength");
    def->tooltip = L("Using “Top surface expansion” may cause a surface that did not previously touch the model's outer walls to now do so.\n"
                     "This can cause contraction marks (such as the hull line) on the outer walls.\n"
                     "By adding a small margin, this contraction will not occur directly on the walls, thereby preventing a visible mark.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("top_surface_expansion_direction", coEnum);
    def->label = L("Top expansion direction");
    def->category = L("Strength");
    def->tooltip = L("Direction in which the top surface expansion grows.\n"
                     " - Inward grows into the holes and gaps left by features rising from the middle of a top surface.\n"
                     " - Outward grows the outer edge of the surface, connecting surfaces separated by features that can divide a surface, such as a lattice pattern.\n"
                     " - Inward and Outward does both.");
    def->enum_keys_map = &ConfigOptionEnum<TopSurfaceExpansionDirection>::get_enum_values();
    def->enum_values.push_back("inward_and_outward");
    def->enum_values.push_back("inward");
    def->enum_values.push_back("outward");
    def->enum_labels.push_back(L("Inward and Outward"));
    def->enum_labels.push_back(L("Inward"));
    def->enum_labels.push_back(L("Outward"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<TopSurfaceExpansionDirection>(TopSurfaceExpansionDirection::InwardAndOutward));

    def = this->add("bottom_surface_expansion", coFloat);
    def->label = L("Bottom surface expansion");
    def->category = L("Strength");
    def->tooltip = L("Expands the bottom surfaces above the first layer, bridges included, by this distance to connect distinct bottom surfaces and fill gaps.\n"
                     "Useful for cases where a bottom surface is interrupted by the part it rests on, such as a plate printed over posts. "
                     "Expanding it lets the bottom or bridge infill run across the posts as one continuous layer, anchored on them.\n"
                     "A bottom surface never grows into a top surface.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("bottom_surface_expansion_margin", coFloat);
    def->label = L("Bottom expansion wall margin");
    def->category = L("Strength");
    def->tooltip = L("Using “Bottom surface expansion” may cause a surface that did not previously touch the model's outer walls to now do so.\n"
                     "This can cause contraction marks on the outer walls.\n"
                     "By adding a small margin, this contraction will not occur directly on the walls, thereby preventing a visible mark.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("bottom_surface_expansion_direction", coEnum);
    def->label = L("Bottom expansion direction");
    def->category = L("Strength");
    def->tooltip = L("Direction in which the bottom surface expansion grows.\n"
                     " - Inward grows into the holes and gaps left by the parts a bottom surface rests on, such as posts under a plate.\n"
                     " - Outward grows the outer edge of the surface further over the part it rests on, connecting surfaces that part separates.\n"
                     " - Inward and Outward does both.");
    def->enum_keys_map = &ConfigOptionEnum<TopSurfaceExpansionDirection>::get_enum_values();
    def->enum_values.push_back("inward_and_outward");
    def->enum_values.push_back("inward");
    def->enum_values.push_back("outward");
    def->enum_labels.push_back(L("Inward and Outward"));
    def->enum_labels.push_back(L("Inward"));
    def->enum_labels.push_back(L("Outward"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<TopSurfaceExpansionDirection>(TopSurfaceExpansionDirection::InwardAndOutward));

    def = this->add("bottom_surface_pattern", coEnum);
    def->label = L("Bottom surface pattern");
    def->category = L("Strength");
    def->tooltip = L("This is the line pattern of bottom surface infill, not including bridge infill.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values = def_top_fill_pattern->enum_values;
    def->enum_labels = def_top_fill_pattern->enum_labels;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipMonotonic));

    def           = this->add("bottom_surface_density", coPercent);
    def->label    = L("Bottom surface density");
    def->category = L("Strength");
    def->tooltip = L("Density of the bottom surface layer. "
                     "Intended for aesthetic or functional purposes, not to fix issues such as over-extrusion.\n"
                     "WARNING: Lowering this value may negatively affect bed adhesion.");
    def->sidetext = ("%");
    def->min      = 10;
    def->max      = 100;
    def->set_default_value(new ConfigOptionPercent(100));

    auto def_top_fill_order = def = this->add("top_surface_fill_order", coEnum);
    def->label = L("Top surface fill order");
    def->category = L("Strength");
    def->tooltip = L("Direction in which top surfaces are filled when using a center-based pattern "
                     "(Concentric, Contour Concentric, Spiral Inset, Archimedean Chords, Octagram Spiral).\n"
                     "Outward starts at the center of the surface, so any excess material is pushed "
                     "towards the edge where it is least visible. Inward starts at the edge and ends "
                     "with the tight curves at the center.\n"
                     "Default uses shortest-path ordering, which may run in either direction.");
    def->enum_keys_map = &ConfigOptionEnum<SurfaceFillOrder>::get_enum_values();
    def->enum_values.push_back("default");
    def->enum_values.push_back("outward");
    def->enum_values.push_back("inward");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("Outward"));
    def->enum_labels.push_back(L("Inward"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SurfaceFillOrder>(SurfaceFillOrder::Default));

    def = this->add("bottom_surface_fill_order", coEnum);
    def->label = L("Bottom surface fill order");
    def->category = L("Strength");
    def->tooltip = L("Direction in which bottom surfaces are filled when using a center-based pattern "
                     "(Concentric, Contour Concentric, Spiral Inset, Archimedean Chords, Octagram Spiral).\n"
                     "Inward starts each surface with the wider outer curves, which improves first layer "
                     "adhesion on build plates where the tight curves at the center may not stick. "
                     "Outward starts at the center, pushing any excess material towards the edge.\n"
                     "Default uses shortest-path ordering, which may run in either direction.");
    def->enum_keys_map = &ConfigOptionEnum<SurfaceFillOrder>::get_enum_values();
    def->enum_values = def_top_fill_order->enum_values;
    def->enum_labels = def_top_fill_order->enum_labels;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SurfaceFillOrder>(SurfaceFillOrder::Default));

    def = this->add("top_surface_global_fill", coBool);
    def->label = L("Top surface global fill");
    def->category = L("Strength");
    def->tooltip = L("Fills each top surface in a single sweep across its holes, instead of filling the areas around the "
                     "holes one after the other. This avoids a visible line where those areas meet, but the extra travel "
                     "takes longer.\n"
                     "Available for the Monotonic line, Rectilinear, Aligned Rectilinear, Contour Concentric, "
                     "Archimedean Chords and Octagram Spiral patterns. The Outward and Inward fill orders already print this way.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("bottom_surface_global_fill", coBool);
    def->label = L("Bottom surface global fill");
    def->category = L("Strength");
    def->tooltip = L("Fills each bottom surface in a single sweep across its holes, instead of filling the areas around the "
                     "holes one after the other. This avoids a visible line where those areas meet, but the extra travel "
                     "takes longer.\n"
                     "Available for the Monotonic line, Rectilinear, Aligned Rectilinear, Contour Concentric, "
                     "Archimedean Chords and Octagram Spiral patterns. The Outward and Inward fill orders already print this way.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    auto def_bridge_pattern = def = this->add("bridge_pattern", coEnum);
    def->label = L("External bridge pattern");
    def->category = L("Strength");
    def->tooltip = L("Line pattern of external bridges.\n\n"
                     "- Auto: Rectilinear between supports, and Wave where the bridge is held from one side only, such as a ledge. "
                     "With supports enabled, Rectilinear everywhere.\n"
                     "- Rectilinear: Straight lines from support to support, in the bridge direction.\n"
                     "- One-way Rectilinear: The same lines, each printed on its own and all starting on the same side, so each one has "
                     "time to cool before the next. The extra travel takes longer.\n"
                     "- Contour Concentric: Loops that follow the outer edge of the bridge, interrupted at its holes.\n"
                     "- Spiral Inset: Loops that follow all the edges of the bridge, joined into a spiral.\n"
                     "- Wave: Lines that spread like waves from where the bridge rests on the layer below. They can also reach out into "
                     "the air from one side, so an overhang may need no support. The walls are printed after them.\n"
                     "- Wave Zig Zag: The same lines, joined at their ends.\n\n"
                     "The loops ignore the bridge direction, and each one holds on to the one before it. They suit openings with "
                     "walls all around, such as round ones.\n\n"
                     "Waves need time to cool: use a very low wave bridge speed and full cooling. With Thick wave bridges, their lines "
                     "are round and thicker than the layer, whatever Thick external bridges says.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values.push_back("auto");
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("onewayrectilinear");
    def->enum_values.push_back("contourconcentric");
    def->enum_values.push_back("spiralinset");
    def->enum_values.push_back("wave");
    def->enum_values.push_back("wavezigzag");
    def->enum_labels.push_back(L("Auto"));
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("One-way Rectilinear"));
    def->enum_labels.push_back(L("Contour Concentric"));
    def->enum_labels.push_back(L("Spiral Inset"));
    def->enum_labels.push_back(L("Wave"));
    def->enum_labels.push_back(L("Wave Zig Zag"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipRectilinear));

    def = this->add("cantilever_bridge_pattern", coEnum);
    def->aliases = { "one_sided_bridge_pattern" };
    def->label = L("Cantilever bridge pattern");
    def->category = L("Strength");
    def->tooltip = L("Line pattern of the external cantilever bridges where lines from support to support would end in the air: ledges "
                     "held from one side, caps on posts held in the middle, and bridges with holes that nothing holds.\n"
                     "By default, it is the same as the external bridge pattern. Auto uses Wave without supports and the external bridge "
                     "pattern with supports enabled. Wave always uses Wave. The other patterns are those of the external bridge pattern.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values = def_bridge_pattern->enum_values;
    def->enum_labels = def_bridge_pattern->enum_labels;
    def->enum_values.insert(def->enum_values.begin(), "same");
    def->enum_labels.insert(def->enum_labels.begin(), L("Same as external bridge pattern"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipSame));

    def = this->add("bridge_fill_order", coEnum);
    def->label = L("External bridge fill order");
    def->category = L("Strength");
    def->tooltip = L("Direction in which external bridges are filled with the Contour Concentric and Spiral Inset patterns.\n"
                     "Inward starts at the edge, for bridges held by the walls around them. Outward starts at the center, "
                     "for those held in the middle, such as a cap on a post.\n"
                     "Default is Inward.");
    def->enum_keys_map = &ConfigOptionEnum<SurfaceFillOrder>::get_enum_values();
    def->enum_values = def_top_fill_order->enum_values;
    def->enum_labels = def_top_fill_order->enum_labels;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SurfaceFillOrder>(SurfaceFillOrder::Default));

    def = this->add("bridge_global_fill", coBool);
    def->label = L("External bridge global fill");
    def->category = L("Strength");
    def->tooltip = L("Fills each external bridge in a single sweep across its holes, instead of filling the areas around the "
                     "holes one after the other, so every line is printed next to the one before it. The extra travel "
                     "takes longer.\n"
                     "Available for the Rectilinear pattern. One-way Rectilinear and Contour Concentric already print this way, and Spiral Inset "
                     "goes around the holes.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("thick_wave_bridges", coBool);
    def->label = L("Thick wave bridges");
    def->category = L("Quality");
    def->tooltip = L("If enabled, waves are round lines thicker than the layer, laid closer than they are wide so that each one melts "
                     "into the one before it, as in the wave overhang research.\n"
                     "If disabled, waves use the same lines as the other external bridges, which follow Thick external bridges.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

	def                = this->add("internal_solid_infill_pattern", coEnum);
    def->label         = L("Internal solid infill pattern");
    def->category      = L("Strength");
    def->tooltip       = L("Line pattern of internal solid infill. if the detect narrow internal solid infill be enabled, the concentric pattern will be used for the small area.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values   = def_top_fill_pattern->enum_values;
    def->enum_labels   = def_top_fill_pattern->enum_labels;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipMonotonic));
    
    def = this->add("outer_wall_line_width", coFloatOrPercent);
    def->label = L("Outer wall");
    def->category = L("Quality");
    def->tooltip = L("Line width of outer wall. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("outer_wall_speed", coFloats);
    def->label = L("Outer wall");
    def->category = L("Speed");
    def->tooltip = L("This is the printing speed for the outer walls of parts. These are generally printed slower than inner walls for higher quality.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\" and \"Max external volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{60});

    def = this->add("small_perimeter_speed", coFloatsOrPercents);
    def->label = L("Small perimeters");
    def->category = L("Speed");
    def->tooltip = L("This separate setting will affect the speed of perimeters having radius <= small_perimeter_threshold "
                   "(usually holes). If expressed as percentage (for example: 80%) it will be calculated "
                   "on the outer wall speed setting above.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\" and, on outer walls, \"Max external volumetric speed\".");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "outer_wall_speed";
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("small_perimeter_threshold", coFloats);
    def->label = L("Small perimeters threshold");
    def->category = L("Speed");
    def->tooltip = L("Sets which walls count as small perimeters. A closed wall loop is printed at the "
                     "\"Small perimeters\" speed when it is no longer than the circumference of a circle of this "
                     "radius (2π × this value). For example, 1 mm covers round loops up to 2 mm in diameter. "
                     "Set to 0 to disable.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def = this->add("small_support_perimeter_speed", coFloatsOrPercents);
    def->label = L("Small support perimeters");
    def->category = L("Speed");
    def->tooltip = L("Same as \"Small perimeters\", but for supports. "
                    "This separate setting is used for support and support interface extrusions that the "
                    "\"Small support perimeters threshold\" counts as small, so with that threshold at 0, the "
                    "default, it has no effect. "
                    "If expressed as a percentage (for example: 80%), it will be calculated on the support or support interface speed setting above.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "support_speed";
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("small_support_perimeter_threshold", coFloats);
    def->label = L("Small support perimeters threshold");
    def->category = L("Speed");
    def->tooltip = L("Sets which support lines count as small. A support line or loop is printed at the "
                     "\"Small support perimeters\" speed when it is no longer than the circumference of a circle of "
                     "this radius (2π × this value). For example, 1 mm covers lines up to 6.28 mm long. "
                     "Set to 0 to disable.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def = this->add("enable_volumetric_speeds", coBool);
    def->label = L("Volumetric speeds");
    def->category = L("Speed");
    def->tooltip = L("Set the speed of each feature as a volumetric flow (mm³/s) instead of a linear speed (mm/s). "
                     "Each line is then printed at its feature's flow divided by the line's cross section, so lines of different "
                     "width or height extrude the same flow. A volumetric speed expressed as a percentage is calculated on the "
                     "filament's \"Max volumetric speed\", which still limits every speed, as \"Max external volumetric speed\" "
                     "does for the visible features.\n\n"
                     "Small perimeter, overhang, ironing and travel speeds keep their own settings, applied over the resulting "
                     "speeds. Calibration prints ignore this option.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    // Orca: named *_volumetric_flow because outer_wall_volumetric_speed is already a custom G-code placeholder.
    const char *flow_tooltip = L("Volumetric flow of this feature when volumetric speeds are enabled. If expressed as a percentage, "
                                 "it is calculated on the filament's \"Max volumetric speed\".\n\n"
                                 "The resulting speed is limited by the filament's \"Max volumetric speed\".");
    const char *walls_flow_tooltip = L("Volumetric flow of this feature when volumetric speeds are enabled. If expressed as a percentage, "
                                       "it is calculated on the filament's \"Max volumetric speed\".\n\n"
                                       "The resulting speed is limited by the filament's \"Max volumetric speed\" and, on outer walls, "
                                       "\"Max external volumetric speed\".");
    const char *external_flow_tooltip = L("Volumetric flow of this feature when volumetric speeds are enabled. If expressed as a percentage, "
                                          "it is calculated on the filament's \"Max volumetric speed\".\n\n"
                                          "The resulting speed is limited by the filament's \"Max volumetric speed\" and "
                                          "\"Max external volumetric speed\".");
    const char *top_flow_tooltip = L("Volumetric flow of this feature when volumetric speeds are enabled. If expressed as a percentage, "
                                     "it is calculated on the filament's \"Max volumetric speed\".\n\n"
                                     "The resulting speed is limited by the filament's \"Max volumetric speed\" and, unless the surface "
                                     "is ironed, \"Max external volumetric speed\".");

    def = this->add("initial_layer_volumetric_flow", coFloatsOrPercents);
    def->label = L("First layer");
    def->full_label = L("First layer volumetric speed");
    def->category = L("Speed");
    def->tooltip = walls_flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(25, true)});

    def = this->add("initial_layer_infill_volumetric_flow", coFloatsOrPercents);
    def->label = L("First layer infill");
    def->full_label = L("First layer infill volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("outer_wall_volumetric_flow", coFloatsOrPercents);
    def->label = L("Outer wall");
    def->full_label = L("Outer wall volumetric speed");
    def->category = L("Speed");
    def->tooltip = external_flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("inner_wall_volumetric_flow", coFloatsOrPercents);
    def->label = L("Inner wall");
    def->full_label = L("Inner wall volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("sparse_infill_volumetric_flow", coFloatsOrPercents);
    def->label = L("Sparse infill");
    def->full_label = L("Sparse infill volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("internal_solid_infill_volumetric_flow", coFloatsOrPercents);
    def->label = L("Internal solid infill");
    def->full_label = L("Internal solid infill volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("top_surface_volumetric_flow", coFloatsOrPercents);
    def->label = L("Top surface");
    def->full_label = L("Top surface volumetric speed");
    def->category = L("Speed");
    def->tooltip = top_flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("gap_infill_volumetric_flow", coFloatsOrPercents);
    def->label = L("Gap infill");
    def->full_label = L("Gap infill volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("support_volumetric_flow", coFloatsOrPercents);
    def->label = L("Support");
    def->full_label = L("Support volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("support_interface_volumetric_flow", coFloatsOrPercents);
    def->label = L("Support interface");
    def->full_label = L("Support interface volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(50, true)});

    def = this->add("bridge_volumetric_flow", coFloatsOrPercents);
    def->label = L("External");
    def->full_label = L("External bridge volumetric speed");
    def->category = L("Speed");
    def->tooltip = external_flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(25, true)});

    def = this->add("internal_bridge_volumetric_flow", coFloatsOrPercents);
    def->label = L("Internal");
    def->full_label = L("Internal bridge volumetric speed");
    def->category = L("Speed");
    def->tooltip = flow_tooltip;
    def->sidetext = L(u8"mm³/s or %");	// cubic millimeters per second, CIS languages need translation
    def->min = 0.1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(40, true)});

    def = this->add("wall_sequence", coEnum);
    def->label = L("Walls printing order");
    def->category = L("Quality");
    def->tooltip = L("Print sequence of the internal (inner) and external (outer) walls.\n\n"
                     "Use Inner/Outer for best overhangs. This is because the overhanging walls can adhere to a neighbouring perimeter while printing. "
                     "However, this option results in slightly reduced surface quality as the external perimeter is deformed by being squashed to the internal perimeter.\n\n"
                     "Use Inner/Outer/Inner for the best external surface finish and dimensional accuracy as the external wall is printed undisturbed from an internal perimeter. "
                     "However, overhang performance will reduce as there is no internal perimeter to print the external wall against. "
                     "This option requires a minimum of 3 walls to be effective as it prints the internal walls from the 3rd perimeter onwards first, "
                     "then the external perimeter and, finally, the first internal perimeter. "
                     "This option is recommended over the Outer/Inner option in most cases.\n\n"
                     "Use Outer/Inner for the same external wall quality and dimensional accuracy benefits of Inner/Outer/Inner option. "
                     "However, the Z seams will appear less consistent as the first extrusion of a new layer starts on a visible surface.");
    def->enum_keys_map = &ConfigOptionEnum<WallSequence>::get_enum_values();
    def->enum_values.push_back("inner wall/outer wall");
    def->enum_values.push_back("outer wall/inner wall");
    def->enum_values.push_back("inner-outer-inner wall");
    def->enum_labels.push_back(L("Inner/Outer"));
    def->enum_labels.push_back(L("Outer/Inner"));
    def->enum_labels.push_back(L("Inner/Outer/Inner"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<WallSequence>(WallSequence::InnerOuter));

    def = this->add("is_infill_first",coBool);
    def->label    = L("Print infill first");
    def->tooltip  = L("Order of wall/infill. When the tickbox is unchecked the walls are printed first, which works best in most cases.\n\nPrinting infill first may help with extreme overhangs as the walls have the neighbouring infill to adhere to. However, the infill will slightly push out the printed walls where it is attached to them, resulting in a worse external surface finish. It can also cause the infill to shine through the external surfaces of the part.\n\nThe first layer still prints its walls first, for bed adhesion, unless \"Print infill first on first layer\" is enabled.");
    def->category = L("Quality");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool{false});

    def = this->add("first_layer_infill_first", coBool);
    def->label    = L("Print infill first on first layer");
    def->tooltip  = L("Also print the infill before the walls on the first layer. When unchecked, the first layer always prints its walls first, which helps them stick to the bed.");
    def->category = L("Quality");
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionBool{false});

    def = this->add("wall_direction", coEnum);
    def->label = L("Wall loop direction");
    def->category = L("Quality");
    def->tooltip = L("The direction which the contour wall loops are extruded when looking down from the top.\nHoles are printed in the opposite direction to the contour to maintain alignment with layers whose contour polygons are incomplete and change direction, also partially forming the contour of a hole.\n\nThis option will be disabled if spiral vase mode is enabled.");
    def->enum_keys_map = &ConfigOptionEnum<WallDirection>::get_enum_values();
    def->enum_values.push_back("ccw");
    def->enum_values.push_back("cw");
    def->enum_labels.push_back(L("Counter clockwise"));
    def->enum_labels.push_back(L("Clockwise"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<WallDirection>(WallDirection::CounterClockwise));

    def = this->add("extruder", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Extruder");
    def->category = L("Extruders");
    //def->tooltip = L("The extruder to use (unless more specific extruder settings are specified). "
    //               "This value overrides perimeter and infill extruders, but not the support extruders.");
    def->min = 0;  // 0 = inherit defaults
    def->enum_labels.push_back(L("default"));  // override label for item 0
    def->enum_labels.push_back("1");
    def->enum_labels.push_back("2");
    def->enum_labels.push_back("3");
    def->enum_labels.push_back("4");
    def->enum_labels.push_back("5");
    def->mode = comAdvanced;

    // Orca: already carried by the BBL/Qidi/Geeetech/Eryone machine profiles, which inherited it from
    // the BambuStudio import; without a definition here it was parsed as an unknown key and dropped.
    def = this->add("extruder_clearance_dist_to_rod", coFloat);
    def->label = L("Distance to rod");
    def->tooltip = L("Horizontal distance of the nozzle tip to the rod's farther edge. Used for collision avoidance in by-object printing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40));

    def = this->add("extruder_clearance_height_to_rod", coFloat);
    def->label = L("Height to rod");
    def->tooltip = L("Distance from the nozzle tip to the lower rod. Used for collision avoidance in by-object printing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40));

    // BBS
    def = this->add("extruder_clearance_height_to_lid", coFloat);
    def->label = L("Height to lid");
    def->tooltip = L("Distance from the nozzle tip to the lid. Used for collision avoidance in by-object printing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(120));

    def = this->add("extruder_clearance_radius", coFloat);
    def->label = L("Radius");
    def->tooltip = L("Clearance radius around extruder: used for collision avoidance in by-object printing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40));

    def = this->add("nozzle_height", coFloat);
    def->label = L("Nozzle height");
    def->tooltip = L("The height of nozzle tip.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloat(2.5));

    def          = this->add("bed_mesh_min", coPoint);
    def->label   = L("Bed mesh min");
    def->tooltip = L(
        "This option sets the min point for the allowed bed mesh area. Due to the probe's XY offset, most printers are unable to probe the "
        "entire bed. To ensure the probe point does not go outside the bed area, the minimum and maximum points of the bed mesh should be "
        "set appropriately. OrcaSlicer ensures that adaptive_bed_mesh_min/adaptive_bed_mesh_max values do not exceed these min/max "
        "points. This information can usually be obtained from your printer manufacturer.\n\nThe default setting is (-99999, -99999), which "
        "means there are no limits, thus allowing probing across the entire bed.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoint(Vec2d(-99999, -99999)));

    def          = this->add("bed_mesh_max", coPoint);
    def->label   = L("Bed mesh max");
    def->tooltip = L(
        "This option sets the max point for the allowed bed mesh area. Due to the probe's XY offset, most printers are unable to probe the "
        "entire bed. To ensure the probe point does not go outside the bed area, the minimum and maximum points of the bed mesh should be "
        "set appropriately. OrcaSlicer ensures that adaptive_bed_mesh_min/adaptive_bed_mesh_max values do not exceed these min/max "
        "points. This information can usually be obtained from your printer manufacturer.\n\nThe default setting is (99999, 99999), which "
        "means there are no limits, thus allowing probing across the entire bed.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoint(Vec2d(99999, 99999)));

    def          = this->add("bed_mesh_probe_distance", coPoint);
    def->label   = L("Probe point distance");
    def->tooltip = L("This option sets the preferred distance between probe points (grid size) for the X and Y directions, with the "
                     "default being 50mm for both X and Y.");
    def->min     = 0;
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionPoint(Vec2d(50, 50)));

    def          = this->add("adaptive_bed_mesh_margin", coFloat);
    def->label   = L("Mesh margin");
    def->tooltip = L("This option determines the additional distance by which the adaptive bed mesh area should be expanded in the XY directions.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("grab_length",coFloats);
    def->label = L("Grab length");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats({0}));

    def = this->add("extruder_colour", coStrings);
    def->label = L("Extruder Color");
    def->tooltip = L("Only used as a visual help on UI.");
    def->gui_type = ConfigOptionDef::GUIType::color;
    // Empty string means no color assigned yet.
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings { "" });

    def = this->add("extruder_offset", coPoints);
    def->label = L("Extruder offset");
    //def->tooltip = L("If your firmware doesn't handle the extruder displacement you need the G-code "
    //               "to take it into account. This option lets you specify the displacement of each extruder "
    //               "with respect to the first one. It expects positive coordinates (they will be subtracted "
    //               "from the XY coordinate).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoints { Vec2d(0,0) });

    def = this->add("filament_flow_ratio", coFloats);
    def->label = L("Flow ratio");
    def->tooltip = L("The material may have volumetric change after switching between molten and crystalline states. "
                     "This setting changes all extrusion flow of this filament in G-code proportionally. "
                     "The recommended value range is between 0.95 and 1.05. "
                     "You may be able to tune this value to get a nice flat surface if there is slight overflow or underflow.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable { 1. });

    def = this->add("print_flow_ratio", coFloat);
    def->label = L("Flow ratio");
    def->category = L("Quality");
    def->tooltip = L("The material may have volumetric change after switching between molten and crystalline states. "
                     "This setting changes all extrusion flow of this filament in G-code proportionally. "
                     "The recommended value range is between 0.95 and 1.05. "
                     "You may be able to tune this value to get a nice flat surface if there is slight overflow or underflow."
                     "\n\nThe final object flow ratio is this value multiplied by the filament flow ratio.");
    def->mode = comAdvanced;
    def->max = 2.f;
    def->min = 0.01f;
    def->set_default_value(new ConfigOptionFloat(1.f));

    def = this->add("enable_pressure_advance", coBools);
    def->label = L("Enable pressure advance");
    def->tooltip = L("Enable pressure advance, auto calibration result will be overwritten once enabled.");
    def->set_default_value(new ConfigOptionBools{ false });

    def = this->add("pressure_advance", coFloats);
    def->label = L("Pressure advance");
    def->tooltip = L("Pressure advance (Klipper) AKA Linear advance factor (Marlin).");
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0.02 });
    
    // Orca: Adaptive pressure advance option and calibration values
    def = this->add("adaptive_pressure_advance", coBools);
    def->label = L("Enable adaptive pressure advance (beta)");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("With increasing print speeds (and hence increasing volumetric flow through the nozzle) and increasing accelerations, "
                     "it has been observed that the effective PA value typically decreases. "
                     "This means that a single PA value is not always 100% optimal for all features and a compromise value is usually used "
                     "that does not cause too much bulging on features with lower flow speed and accelerations while also not causing gaps on faster features.\n\n"
                     "This feature aims to address this limitation by modeling the response of your printer's extrusion system depending "
                     "on the volumetric flow speed and acceleration it is printing at. Internally, it generates a fitted model that can extrapolate the needed pressure "
                     "advance for any given volumetric flow speed and acceleration, which is then emitted to the printer depending on the current print conditions.\n\n"
                     "When enabled, the pressure advance value above is overridden. However, a reasonable default value above is "
                     "strongly recommended to act as a fallback and for when tool changing.\n\n");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{ false });

    // Orca: Adaptive pressure advance option and calibration values
    def = this->add("adaptive_pressure_advance_model", coStrings);
    def->label = L("Adaptive pressure advance measurements (beta)");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Add sets of pressure advance (PA) values, the volumetric flow speeds and accelerations they were measured at, separated by a comma. "
                     "One set of values per line. For example\n"
                     "0.04,3.96,3000\n0.033,3.96,10000\n0.029,7.91,3000\n0.026,7.91,10000\n\n"
                     "How to calibrate:\n"
                     "1. Run the pressure advance test for at least 3 speeds per acceleration value. It is recommended that the test is run "
                     "for at least the speed of the external perimeters, the speed of the internal perimeters and the fastest feature "
                     "print speed in your profile (usually its the sparse or solid infill). Then run them for the same speeds for the slowest and fastest print accelerations, "
                     "and no faster than the recommended maximum acceleration as given by the Klipper input shaper\n"
                     "2. Take note of the optimal PA value for each volumetric flow speed and acceleration. You can find the flow number by selecting "
                     "flow from the color scheme drop down and move the horizontal slider over the PA pattern lines. The number should be visible "
                     "at the bottom of the page. The ideal PA value should be decreasing the higher the volumetric flow is. "
                     "If it is not, confirm that your extruder is functioning correctly. The slower and with less acceleration you print, "
                     "the larger the range of acceptable PA values. If no difference is visible, use the PA value from the faster test\n"
                     "3. Enter the triplets of PA values, Flow and Accelerations in the text box here and save your filament profile.");
    def->mode = comAdvanced;
    //def->gui_flags = "serialized";
    def->multiline = true;
    def->full_width = true;
    def->height = 15;
    def->set_default_value(new ConfigOptionStrings{"0,0,0\n0,0,0"});
    
    // xgettext:no-c-format, no-boost-format
    def = this->add("adaptive_pressure_advance_overhangs", coBools);
    def->label = L("Enable adaptive pressure advance within features (beta)");
    def->tooltip = L("Enable adaptive PA whenever there are flow changes in a feature, such as line width changes in a corner or overhangs.\n\n" 
					"Not compatible with Prusa printers as they pause to process PA changes, which causes delays and defects.\n\n"
					"This is an experimental option, as if the PA profile is not set accurately, it will cause uniformity issues.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools{ false });

    def = this->add("adaptive_pressure_advance_bridges", coFloats);
    def->label = L("Static pressure advance for bridges");
    def->tooltip = L("Static pressure advance value for bridges. Set to 0 to apply the same pressure advance as "
					"equivalent walls (using adaptive settings if enabled).\n\n"
                    "A lower PA value when printing bridges helps reduce the appearance of slight under-extrusion immediately after bridges. "
                    "This is caused by the pressure drop in the nozzle when printing in the air and a lower PA helps counteract this.");
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0.0 });

    def = this->add("line_width", coFloatOrPercent);
    def->label = L("Default");
    def->category = L("Quality");
    def->tooltip = L("Default line width if other line widths are set to 0. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("reduce_fan_stop_start_freq", coBools);
    def->label = L("Keep fan always on");
    def->tooltip = L("Enabling this setting means that part cooling fan will never stop entirely and will instead run at least at minimum speed to reduce the frequency of starting and stopping.");
    def->set_default_value(new ConfigOptionBools { false });

    def = this->add("dont_slow_down_outer_wall", coBools);
    def->label = L("Don't slow down outer walls");
    def->tooltip = L("If enabled, this setting will ensure external perimeters are not slowed down to meet the minimum layer time. "
                     "This is particularly helpful in the below scenarios:\n"
                     "1. To avoid changes in shine when printing glossy filaments\n"
                     "2. To avoid changes in external wall speed which may create slight wall artifacts that appear like Z banding\n"
                     "3. To avoid printing at speeds which cause VFAs (fine artifacts) on the external walls");
    def->set_default_value(new ConfigOptionBools { false });

    def = this->add("fan_cooling_layer_time", coFloats);
    def->label = L("Layer time");
    def->tooltip = L("The part cooling fan will be enabled for layers where the estimated time is shorter than this value. Fan speed is interpolated between the minimum and maximum fan speeds according to layer printing time.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->max = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats{ 60.0f });

    def           = this->add("default_filament_colour", coStrings);
    def->label    = L("Default color");
    def->tooltip  = L("Default filament color.\n"
                      "Right click to reset value to system default.");
    def->gui_type = ConfigOptionDef::GUIType::color;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("filament_colour", coStrings);
    def->label = L("Color");
    def->tooltip = L("Only used as a visual help on UI.");
    def->gui_type = ConfigOptionDef::GUIType::color;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{ "#F2754E" });

    // PS
    def = this->add("filament_notes", coStrings);
    def->label = L("Filament notes");
    def->tooltip = L("You can put your notes regarding the filament here.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings { "" });


    def = this->add("filament_multi_colour", coStrings);
    def->set_default_value(new ConfigOptionStrings{""});

    // 0: gradient color, 1: default color(single or multi color)
    def = this->add("filament_colour_type", coStrings);
    def->set_default_value(new ConfigOptionStrings{"1"}); // Init as default color

    //bbs
    def          = this->add("required_nozzle_HRC", coInts);
    def->label   = L("Required nozzle HRC");
    def->tooltip = L("Minimum HRC of nozzle required to print the filament. A value of 0 means no checking of the nozzle\'s HRC.");
    def->min     = 0;
    def->max     = 500;
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("filament_map", coInts);
    def->label = L("Filament map to extruder");
    def->tooltip = L("Filament map to extruder.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{1});

    // Multi-nozzle: per-filament map to the config slot identified by (extruder, nozzle_volume_type).
    // Engine-internal per-filament slot map: recomputed at apply time from filament_map (plus the
    // per-filament volume map when an extruder exposes several volume types) and used to key the
    // retract-override fallback; never a user input and never part of the exported full config.
    // Internal use only, no translation.
    def = this->add("filament_map_2", coInts);
    def->label = "Filament map plus for multi nozzle";
    def->tooltip = "Filament map to the index identified by extruder and nozzle_volume_type";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{1});

    // Per-filament nozzle-volume-type override (multi-volume/Hybrid). Round-trips through .3mf
    // plate metadata (filament_volume_maps) and steers per-filament slot resolution when an
    // extruder exposes several volume types. Producers: the GUI full-config composition injects
    // a filament-count-sized map (plate map, else per-extruder defaults) and the project config
    // keeps it sized; expansion trusts the map only when its size matches the filament count
    // (CLI runs may still carry the 1-element default).
    def = this->add("filament_volume_map", coInts);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{(int)(NozzleVolumeType::nvtStandard)});

    def = this->add("physical_extruder_map",coInts);
    // internal use only, don't need translation
    def->label = "Map the logical extruder to physical extruder";
    def->tooltip = "Map the logical extruder to physical extruder.";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("filament_map_mode", coEnum);
    // internal use only, don't need translation
    def->label = "filament mapping mode";
    def->tooltip = "Filament mapping mode used as plate param.";
    def->enum_keys_map = &ConfigOptionEnum<FilamentMapMode>::get_enum_values();
    def->enum_values.push_back("Auto For Flush");
    def->enum_values.push_back("Auto For Match");
    def->enum_values.push_back("Manual");
    def->enum_values.push_back("Nozzle Manual");
    def->enum_values.push_back("Default");
    def->enum_labels.push_back(L("Auto For Flush"));
    def->enum_labels.push_back(L("Auto For Match"));
    def->enum_labels.push_back(L("Manual"));
    def->enum_labels.push_back(L("Nozzle Manual"));
    def->enum_labels.push_back(L("Default"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

    // Per-filament -> physical-nozzle assignment. Written back by the grouping engine after
    // slicing (all non-sequential modes) and read back to the plate config; a user input only
    // in fully-manual mode (fmmNozzleManual). Dumped in the g-code header for diagnostics.
    // Internal use only, no translation.
    def = this->add("filament_diameter_map", coStrings);
    def->set_default_value(new ConfigOptionStrings {});

    def = this->add("multi_nozzle_diameter_mode", coBool);
    def->set_default_value(new ConfigOptionBool(false));

    // Studio: the global support z gaps of multi-diameter mode. Project-only, like multi_nozzle_diameter_mode,
    // and kept out of the static PrintConfig layout. -1 is auto: the gap follows the support nozzle.
    def = this->add("project_support_top_z_distance", coFloat);
    def->label = L("Top Z distance");
    def->category = L("Support");
    def->tooltip = L("The z gap between the top support interface and object. -1 means auto: the gap follows "
                     "the support nozzle.");
    def->sidetext = L("mm");
    def->min = -1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-1));

    def = this->add("project_support_bottom_z_distance", coFloat);
    def->label = L("Bottom Z distance");
    def->category = L("Support");
    def->tooltip = L("The z gap between the bottom support interface and object. -1 means auto: the gap follows "
                     "the support nozzle.");
    def->sidetext = L("mm");
    def->min = -1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-1));

    def = this->add("filament_nozzle_map", coInts);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{1});

    def = this->add("filament_flush_temp", coInts);
    def->label = L("Flush temperature");
    def->tooltip = L("Temperature when flushing filament. 0 indicates the upper bound of the recommended nozzle temperature range.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->min = 0;
    def->max = max_temp;
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->set_default_value(new ConfigOptionIntsNullable{0});

    // Fast-purge flush temperature: used only when prime_volume_mode==Fast.
    // Default 0 (fall back to the recommended-range upper bound, identical to filament_flush_temp),
    // so the key is inert for the shipping fleet. Kept out of the g-code config block (banned_keys).
    def = this->add("filament_flush_temp_fast", coInts);
    def->label = L("Flush temperature");
    def->tooltip = L("Flush temperature used in fast purge mode.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->min = 0;
    def->max = max_temp;
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->set_default_value(new ConfigOptionIntsNullable{0});

    def = this->add("filament_flush_volumetric_speed", coFloats);
    def->label = L("Flush volumetric speed");
    def->tooltip = L("Volumetric speed when flushing filament. 0 indicates the max volumetric speed.");
    def->mode = comAdvanced;
    def->nullable = true;
    def->min = 0;
    def->max = 200;
    def->sidetext = L(u8"mm³/s");	// cubic millimeters per second, CIS languages need translation
    def->set_default_value(new ConfigOptionFloatsNullable{ 0 });

    def = this->add("filament_max_volumetric_speed", coFloats);
    def->label = L("Max volumetric speed");
    def->tooltip = L("This setting is the volume of filament that can be melted and extruded per second. Printing speed is limited by max volumetric speed, in case of too high and unreasonable speed setting. This value cannot be zero.");
    def->sidetext = L(u8"mm³/s");	// cubic millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 2. });

    def = this->add("filament_max_external_volumetric_speed", coFloats);
    def->label = L("Max external volumetric speed");
    def->tooltip = L("Lower volumetric speed limit for the visible external features: outer walls, external bridges and overhang walls, "
                     "and top surfaces that are not ironed. It applies on top of the max volumetric speed. 0 means no extra limit.\n\n"
                     "Set it to the highest flow at which this material still prints glossy, to keep the surface finish while the "
                     "rest of the print runs at the max volumetric speed.");
    def->sidetext = L(u8"mm³/s");	// cubic millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("machine_load_filament_time", coFloat);
    def->label = L("Filament load time");
    def->tooltip = L("Time to load new filament when switch filament. It's usually applicable for single-extruder multi-material machines. "
                     "For tool changers or multi-tool machines, it's typically 0. For statistics only.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("machine_unload_filament_time", coFloat);
    def->label = L("Filament unload time");
    def->tooltip = L("Time to unload old filament when switch filament. It's usually applicable for single-extruder multi-material machines. "
                     "For tool changers or multi-tool machines, it's typically 0. For statistics only.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("machine_tool_change_time", coFloat);
    def->label = L("Tool change time");
    def->tooltip = L("Time taken to switch tools. It's usually applicable for tool changers or multi-tool machines. "
                     "For single-extruder multi-material machines, it's typically 0. For statistics only.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat { 0. });


    def = this->add("support_object_skip_flush", coBool);
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("bed_temperature_formula", coEnum);
    def->label = L("Bed temperature type");
    def->tooltip = L("This option determines how the bed temperature is set during slicing: based on the temperature of the first filament or the highest temperature of the printed filaments.");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<BedTempFormula>::get_enum_values();
    def->enum_values.push_back("by_first_filament");
    def->enum_values.push_back("by_highest_temp");
    def->enum_labels.push_back(L("By First filament"));
    def->enum_labels.push_back(L("By Highest Temp"));
    def->set_default_value(new ConfigOptionEnum<BedTempFormula>(BedTempFormula::btfHighestTemp));

    def = this->add("nozzle_flush_dataset", coInts);
    def->nullable = true;
    def->set_default_value(new ConfigOptionIntsNullable{0});

    def = this->add("filament_diameter", coFloats);
    def->label = L("Diameter");
    def->tooltip = L("Filament diameter is used to calculate extrusion variables in G-code, so it is important that this is accurate and precise.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats { 1.75 });

    /*
        Large format printers with print volumes in the order of 1m^3 generally use pellets for printing.
        The overall tech is very similar to FDM printing. 
        It is FDM printing, but instead of filaments, it uses pellets.

        The difference here is that where filaments have a filament_diameter that is used to calculate 
        the volume of filament ingested, pellets have a particular flow_coefficient that is empirically 
        devised for that particular pellet.

        pellet_flow_coefficient is basically a measure of the packing density of a particular pellet.
        Shape, material and density of an individual pellet will determine the packing density and
        the only thing that matters for 3d printing is how much of that pellet material is extruded by 
        one turn of whatever feeding mehcanism/gear your printer uses. You can emperically derive that
        for your own pellets for a particular printer model.

        We are translating the pellet_flow_coefficient into filament_diameter so that everything works just like it 
        does already with very minor adjustments.

        filament_diameter = sqrt( (4 * pellet_flow_coefficient) / PI )

        sqrt just makes the relationship between flow_coefficient and volume linear.

        higher packing density -> more material extruded by single turn -> higher pellet_flow_coefficient -> treated as if a filament of larger diameter is being used
        All other calculations remain the same for slicing.
    */

    def = this->add("pellet_flow_coefficient", coFloats);
    def->label = L("Pellet flow coefficient");
    def->tooltip = L("Pellet flow coefficient is empirically derived and allows for volume calculation for pellet printers.\n\nInternally it is converted to filament_diameter. All other volume calculations remain the same.\n\nfilament_diameter = sqrt( (4 * pellet_flow_coefficient) / PI )");
    def->min = 0;
    def->set_default_value(new ConfigOptionFloats{ 0.4157 });

    def = this->add("filament_adaptive_volumetric_speed", coBools);
    def->label = L("Adaptive volumetric speed");
    def->tooltip = L("When enabled, the extrusion flow is limited by the smaller of "
        "the fitted value (calculated from line width and layer height) and the user-defined maximum flow."
        " When disabled, only the user-defined maximum flow is applied.\n\n"
        "Note: Experimental and incomplete feature imported from BBS. Functional for some profiles that already have the variable saved.");
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionBoolsNullable {false});

    def        = this->add("volumetric_speed_coefficients", coStrings);
    def->label = L("Max volumetric speed multinomial coefficients");
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("filament_shrink", coPercents);
    def->label = L("Shrinkage (XY)");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Enter the shrinkage percentage that the filament will get after cooling (94% if you measure 94mm instead of 100mm). "
        "The part will be scaled in XY to compensate. For multi-material prints, ensure filament shrinkage matches across all used filaments.\n"
        "Be sure to allow enough space between objects, as this compensation is done after the checks.");
    def->sidetext = "%";
    def->ratio_over = "";
    def->min = 50;
    def->max = 150;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercents{ 100 });
    
    def = this->add("filament_shrinkage_compensation_z", coPercents);
    def->label = L("Shrinkage (Z)");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Enter the shrinkage percentage that the filament will get after cooling (94% if you measure 94mm instead of 100mm)."
        " The part will be scaled in Z to compensate.");
    def->sidetext = "%";
    def->ratio_over = "";
    def->min = 50;
    def->max = 150;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercents{ 100 });

    def           = this->add("filament_adhesiveness_category", coInts);
    def->label    = L("Adhesiveness Category");
    def->tooltip  = L("Filament category.");
    def->min      = 0;
    def->mode     = comDevelop;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("filament_loading_speed", coFloats);
    def->label = L("Loading speed");
    def->tooltip = L("Speed used for loading the filament on the wipe tower.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 28. });

    def = this->add("filament_loading_speed_start", coFloats);
    def->label = L("Loading speed at the start");
    def->tooltip = L("Speed used at the very beginning of loading phase.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 3. });

    def = this->add("filament_unloading_speed", coFloats);
    def->label = L("Unloading speed");
    def->tooltip = L("Speed used for unloading the filament on the wipe tower (does not affect initial part of unloading just after ramming).");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 90. });

    def = this->add("filament_unloading_speed_start", coFloats);
    def->label = L("Unloading speed at the start");
    def->tooltip = L("Speed used for unloading the tip of the filament immediately after ramming.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 100. });

    def = this->add("filament_toolchange_delay", coFloats);
    def->label = L("Delay after unloading");
    def->tooltip = L("Time to wait after the filament is unloaded. "
                   "May help to get reliable tool changes with flexible materials "
                   "that may need more time to shrink to original dimensions.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_cooling_moves", coInts);
    def->label = L("Number of cooling moves");
    def->tooltip = L("Filament is cooled by being moved back and forth in the "
                   "cooling tubes. Specify desired number of these moves.");
    def->min = 0;
    def->max = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts { 4 });

    def = this->add("filament_stamping_loading_speed", coFloats);
    def->label = L("Stamping loading speed");
    def->tooltip = L("Speed used for stamping.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_stamping_distance", coFloats);
    def->label = L("Stamping distance measured from the center of the cooling tube");
    def->tooltip = L("If set to non-zero value, filament is moved toward the nozzle between the individual cooling moves (\"stamping\"). "
                     "This option configures how long this movement should be before the filament is retracted again.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_cooling_initial_speed", coFloats);
    def->label = L("Speed of the first cooling move");
    def->tooltip = L("Cooling moves are gradually accelerating beginning at this speed.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 2.2 });

    def = this->add("filament_minimal_purge_on_wipe_tower", coFloats);
    def->label = L("Minimal purge on wipe tower");
    def->tooltip = L("After a tool change, the exact position of the newly loaded filament inside "
                     "the nozzle may not be known, and the filament pressure is likely not yet stable. "
                     "Before purging the print head into an infill or a sacrificial object, Orca Slicer will always prime "
                     "this amount of material into the wipe tower to produce successive infill or sacrificial object extrusions reliably.");
    def->sidetext = L(u8"mm³");	// cubic millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 15. });

    def = this->add("filament_cooling_before_tower", coFloats);
    def->label = L("Wipe tower cooling");
    def->tooltip = L("Temperature drop before entering the wipe tower.");
    def->sidetext = L(u8"\u2103" /* °C */); // degrees Celsius, CIS languages need translation
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable { 10. });

    def = this->add("filament_tower_interface_pre_extrusion_dist", coFloats);
    def->label = L("Interface layer pre-extrusion distance");
    def->tooltip = L("Pre-extrusion distance for prime tower interface layer (where different materials meet).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 10. });

    def = this->add("filament_tower_interface_pre_extrusion_length", coFloats);
    def->label = L("Interface layer pre-extrusion length");
    def->tooltip = L("Pre-extrusion length for prime tower interface layer (where different materials meet).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_tower_ironing_area", coFloats);
    def->label = L("Tower ironing area");
    def->tooltip = L("Ironing area for prime tower interface layer (where different materials meet).");
    def->sidetext = L(u8"mm²");	// square millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 4. });

    def = this->add("filament_tower_interface_purge_volume", coFloats);
    def->label = L("Interface layer purge length");
    def->tooltip = L("Purge length for prime tower interface layer (where different materials meet).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 20. });

    def = this->add("filament_tower_interface_print_temp", coInts);
    def->label = L("Interface layer print temperature");
    def->tooltip = L("Print temperature for prime tower interface layer (where different materials meet). If set to -1, use max recommended nozzle temperature.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = -1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts { -1 });

    def = this->add("filament_cooling_final_speed", coFloats);
    def->label = L("Speed of the last cooling move");
    def->tooltip = L("Cooling moves are gradually accelerating towards this speed.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 3.4 });

    def = this->add("filament_ramming_parameters", coStrings);
    def->label = L("Ramming parameters");
    def->tooltip = L("This string is edited by RammingDialog and contains ramming specific parameters.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings { "120 100 6.6 6.8 7.2 7.6 7.9 8.2 8.7 9.4 9.9 10.0|"
       " 0.05 6.6 0.45 6.8 0.95 7.8 1.45 8.3 1.95 9.7 2.45 10 2.95 7.6 3.45 7.6 3.95 7.6 4.45 7.6 4.95 7.6" });

    def = this->add("filament_multitool_ramming", coBools);
    def->label = L("Enable ramming for multi-tool setups");
    def->tooltip = L("Perform ramming when using multi-tool printer (i.e. when the 'Single Extruder Multimaterial' in Printer Settings is unchecked). "
                     "When checked, a small amount of filament is rapidly extruded on the wipe tower just before the tool change. "
                     "This option is only used when the wipe tower is enabled.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools { false });

    def = this->add("filament_multitool_ramming_volume", coFloats);
    def->label = L("Multi-tool ramming volume");
    def->tooltip = L("The volume to be rammed before the tool change.");
    def->sidetext = L(u8"mm³");	// cubic millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 10. });

    def = this->add("filament_multitool_ramming_flow", coFloats);
    def->label = L("Multi-tool ramming flow");
    def->tooltip = L("Flow used for ramming the filament before the tool change.");
    def->sidetext = L(u8"mm³/s");	// cubic millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 10. });
    
    def = this->add("filament_density", coFloats);
    def->label = L("Density");
    def->tooltip = L("Filament density, for statistical purposes only.");
    def->sidetext = L(u8"g/cm³");	// grams per cubic centimeter, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_type", coStrings);
    def->label = L("Type");
    def->tooltip = L("Filament material type");
    def->gui_type = ConfigOptionDef::GUIType::f_enum_open;
    def->gui_flags = "show_value";

    // Populate the enum values using the shared material type database
    for (const auto& filament : MaterialType::all()) {
        def->enum_values.push_back(filament.name);
    }

    def->mode = comSimple;
    def->set_default_value(new ConfigOptionStrings { "PLA" });

    def = this->add("filament_soluble", coBools);
    def->label = L("Soluble material");
    def->tooltip = L("Soluble material is commonly used to print supports and support interfaces.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools { false });

    def           = this->add("filament_change_length", coFloats);
    def->label    = L("Filament ramming length");
    def->tooltip  = L("When changing the extruder, it is recommended to extrude a certain length of filament from the original extruder. This helps minimize nozzle oozing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{10});

    def = this->add("filament_is_support", coBools);
    def->label = L("Support material");
    def->tooltip = L("Support material is commonly used to print supports and support interfaces.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools { false });

    // Mixed-color filament. A slot flagged here is virtual: it is not loaded into any
    // physical extruder, but resolved at slicing time into the physical filaments listed
    // in filament_mixed_components, blended either by splitting each layer into
    // sub-layers or by alternating whole layers (see enable_mixed_color_sublayer).
    def          = this->add("filament_is_mixed", coBools);
    def->label   = L("Is mixed filament");
    def->tooltip = L("Whether this filament slot is a mixed filament composed of multiple physical filaments");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionBools{false});

    def          = this->add("filament_mixed_components", coStrings);
    def->label   = L("Mixed filament components");
    def->tooltip = L("Comma-separated 1-based indices of component filaments, e.g. \"1,3\"");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});

    def          = this->add("filament_mixed_sublayer_ratios", coStrings);
    def->label   = L("Mixed filament sublayer ratios");
    def->tooltip = L("Comma-separated ratio values summing to 1.0, e.g. \"0.7,0.3\"");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});

    def          = this->add("filament_mixed_gradient", coBools);
    def->label   = L("Mixed filament gradient");
    def->tooltip = L("Enable Z-direction gradient mode for mixed filament sub-layers. "
                     "When enabled, the sub-layer ratios vary linearly across layers.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionBools{false});

    def          = this->add("filament_mixed_gradient_range", coStrings);
    def->label   = L("Mixed filament gradient range");
    def->tooltip = L("Start and end ratios for the first component in gradient mode. "
                     "Comma-separated pair, e.g. \"0.10,0.90\" means 10% to 90%.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});

    def          = this->add("filament_mixed_gradient_curve", coStrings);
    def->label   = L("Mixed filament gradient curve");
    def->tooltip = L("Optional Photoshop-style custom curve mapping Z progress to the first "
                     "component ratio. Encoded as pipe-separated control points, "
                     "either \"x,y\" (legacy) or \"x,y,m_in,m_out\" when a tangent override "
                     "is needed (empty token or \"nan\" means use PCHIP default). "
                     "x in [0,1]; y is clamped to the configured ratio range, "
                     "e.g. \"0,0.15|0.5,0.50|1,0.85\". When empty, the linear "
                     "gradient_range is used instead.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});

    def          = this->add("filament_mixed_gradient_per_part", coBools);
    def->label   = L("Mixed filament per-part gradient");
    def->tooltip = L("When gradient mode is enabled, apply the gradient to each part of an "
                     "assembly independently rather than treating the whole assembly as one "
                     "Z range.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionBools{false});

    // defined in bits
    // 0 means cannot support, 1 means support
    // 0 bit: can support in left extruder
    // 1 bit: can support in right extruder
    def          = this->add("filament_printable", coInts);
    def->label   = L("Filament printable");
    def->tooltip = L("The filament is printable in extruder.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionInts{3});

    // A single 32-bit int encodes the compatibility level of a filament across all extruders (up to 10).
    // Every 3 bits represent one extruder: bits [3*i, 3*i+2] -> extruder i.
    // Compatibility levels: 0 = printable, 1 = error, 2 = critical warning, 3 = warning (4-7 reserved).
    // Default 0 (printable) keeps the key inert for filaments/printers that do not declare it.
    def          = this->add("filament_extruder_compatibility", coInts);
    def->label   = L("Filament-extruder compatibility");
    def->tooltip = L("A single 32-bit int encoding the compatibility level of a filament across all extruders (up to 10). "
                     "Every 3 bits represent one extruder (bits [3*i, 3*i+2] for extruder i). "
                     "0: printable, 1: error, 2: critical warning, 3: warning, 4-7: reserved.");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionInts{0});

    // BBS
    def = this->add("temperature_vitrification", coInts);
    def->label = L("Softening temperature");
    def->tooltip = L("The material softens at this temperature, so when the bed temperature is equal to or greater than this, it\'s highly recommended to open the front door and/or remove the upper glass to avoid clogs.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts{ 100 });

    // Per-filament safe hotend temperature for fin extrusion on hotend-rack printers (H3C).
    // Read by the machine G-code templates as {fins_extrude_safe_temp[...]}. Ported from BambuStudio.
    def = this->add("fins_extrude_safe_temp", coInts);
    def->label = L("Fin extrude safe temperature");
    def->tooltip = L("Safe hotend temperature for fin extrusion. 0 means disabled. Accessible in custom G-code via fins_extrude_safe_temp.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->mode = comAdvanced;
    def->min = 0;
    def->max = 350;
    def->set_default_value(new ConfigOptionInts{ 0 });

    def = this->add("filament_cost", coFloats);
    def->label = L("Price");
    def->tooltip = L("Filament price, for statistical purposes only.");
    def->sidetext = L("money/kg");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("filament_settings_id", coStrings);
    def->set_default_value(new ConfigOptionStrings { "" });
    //BBS: open this option to command line
    //def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_ids", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    // Project only: per variable-length filament option, the number of values each filament owns.
    def = this->add("filament_dev_value_count", coStrings);
    def->label = "Filament device value count";
    def->tooltip = "Filament device value count";
    def->set_default_value(new ConfigOptionStrings {});
    def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_vendor", coStrings);
    def->label = L("Vendor");
    def->tooltip = L("Vendor of filament. For show only.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{L("(Undefined)")});
    def->cli = ConfigOptionDef::nocli;

    def = this->add("infill_direction", coFloat);
    def->label = L("Sparse infill direction");
    def->category = L("Strength");
    def->tooltip = L("This is the angle for sparse infill pattern, which controls the start or main direction of lines.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 360;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45));

    def = this->add("solid_infill_direction", coFloat);
    def->label = L("Solid infill direction");
    def->category = L("Strength");
    def->tooltip = L("Angle for solid infill pattern, which controls the start or main direction of line.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 360;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45));

    def = this->add("top_layer_direction", coFloat);
    def->label = L("Top layer direction");
    def->category = L("Strength");
    def->tooltip = L("Fixed angle for the top solid infill and ironing lines.\nSet to -1 to follow the default solid infill direction.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = -1;
    def->max = 360;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(-1));

    def = this->add("bottom_layer_direction", coFloat);
    def->label = L("Bottom layer direction");
    def->category = L("Strength");
    def->tooltip = L("Fixed angle for the bottom solid infill lines.\nSet to -1 to follow the default solid infill direction.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = -1;
    def->max = 360;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(-1));

    def = this->add("sparse_infill_density", coPercent);
    def->label = L("Sparse infill density");
    def->category = L("Strength");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Density of internal sparse infill, 100% turns all sparse infill into solid infill and internal solid infill pattern will be used.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->set_default_value(new ConfigOptionPercent(20));

    def           = this->add("align_infill_direction_to_model", coBool);
    def->label    = L("Align directions to model");
    def->category = L("Strength");
    def->tooltip  = L("Aligns infill, bridge, ironing, and top/bottom surface directions to follow the model's orientation on the build plate.\n"
                      "When enabled, these directions rotate together with the model so the printed features keep their intended orientation "
                      "relative to the part, preserving optimal strength and surface characteristics regardless of how the model is placed.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("extra_solid_infills", coString);
    def->label    = L("Insert solid layers");
    def->category = L("Strength");
    def->tooltip  = L("Insert solid infill at specific layers. Use N to insert every Nth layer, N#K to insert K consecutive solid layers every N layers (K is optional, e.g. '5#' equals '5#1'), or a comma-separated list (e.g. 1,7,9) to insert at explicit layers. Layers are 1-based.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionString());


    // Infill multiline
    def             = this->add("fill_multiline", coInt);
    def->label      = L("Fill Multiline");
    def->category   = L("Strength");
    def->tooltip    = L("Using multiple lines for the infill pattern, if supported by infill pattern.");
    def->min = 1;
    def->max = 10; // Maximum number of lines for infill pattern
    def->set_default_value(new ConfigOptionInt(1));

    def             = this->add("sparse_infill_strategy", coEnum);
    def->label      = L("Sparse infill strategy");
    def->category   = L("Strength");
    def->tooltip    = L("How the lines of the Grid, Triangles, Tri-hexagon, Cubic, Quarter Cubic, Adaptive Cubic and "
                        "Support Cubic patterns meet.\n"
                        " - Default: crossing with a single line, non-crossing with multiline infill.\n"
                        " - Crossing: the lines run straight across each other. With multiline infill, the lines of two "
                        "walls overlap where they cross.\n"
                        " - Non-crossing: the lines turn back where they meet instead of crossing, so the walls touch "
                        "without overlapping.");
    def->enum_keys_map = &ConfigOptionEnum<InfillStrategy>::get_enum_values();
    def->enum_values.push_back("default");
    def->enum_values.push_back("crossing");
    def->enum_values.push_back("non_crossing");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("Crossing"));
    def->enum_labels.push_back(L("Non-crossing"));
    def->mode       = comExpert;
    def->set_default_value(new ConfigOptionEnum<InfillStrategy>(InfillStrategy::Default));

    def             = this->add("adaptive_infill_mode", coEnum);
    def->label      = L("Adaptive density (experimental)");
    def->category   = L("Strength");
    def->tooltip    = L("Grades the Gyroid and TPMS infill inside the object: its cells grow from the surface of the "
                        "object towards its center. The sparse infill density is used at the surface and the interior "
                        "density at the center.\n"
                        "Distance warp, Smooth blend and Stepped shells follow the distance to the nearest surface, "
                        "including the top and bottom, with the interior density at the point farthest from it:\n"
                        " - Distance warp: one continuous pattern, stretched and sheared where the distance changes "
                        "across directions, as in plates and long parts.\n"
                        " - Smooth blend: the patterns of neighbouring densities blended into each other, with small "
                        "loops where they meet.\n"
                        " - Stepped shells: shells of the regular pattern at densities about 1.5 times apart, their "
                        "lines joined along the shell boundaries.\n"
                        " - Lobes: follows the 3D shape of the object, including its top and bottom. Every lobe, a part "
                        "joined to the rest by a narrower neck, is graded towards its own center.\n"
                        " - Normal Z, Y or X: follows the sections of the object normal to that axis, so the density "
                        "does not change along it.");
    def->enum_keys_map = &ConfigOptionEnum<AdaptiveInfillMode>::get_enum_values();
    def->enum_values.push_back("disabled");
    def->enum_values.push_back("distance_warp");
    def->enum_values.push_back("smooth_blend");
    def->enum_values.push_back("stepped_shells");
    def->enum_values.push_back("lobes");
    def->enum_values.push_back("normal_z");
    def->enum_values.push_back("normal_y");
    def->enum_values.push_back("normal_x");
    def->enum_labels.push_back(L("Disabled"));
    def->enum_labels.push_back(L("Distance warp"));
    def->enum_labels.push_back(L("Smooth blend"));
    def->enum_labels.push_back(L("Stepped shells"));
    def->enum_labels.push_back(L("Lobes"));
    def->enum_labels.push_back(L("Normal Z"));
    def->enum_labels.push_back(L("Normal Y"));
    def->enum_labels.push_back(L("Normal X"));
    def->mode       = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<AdaptiveInfillMode>(AdaptiveInfillMode::Disabled));

    def             = this->add("adaptive_infill_interior_density", coPercent);
    def->label      = L("Interior density");
    def->category   = L("Strength");
    def->tooltip    = L("Density of the adaptive infill at the center of the object.");
    def->sidetext   = "%";
    def->min        = 1;
    def->max        = 100;
    def->mode       = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(5));

    def             = this->add("adaptive_infill_gradient", coEnum);
    def->label      = L("Adaptive gradient");
    def->category   = L("Strength");
    def->tooltip    = L("How the density changes from the surface to the center of the object.\n"
                        "Linear: the density changes at a constant rate.\n"
                        "Quadratic: the density stays close to the sparse infill density near the surface and "
                        "changes faster towards the center.\n"
                        "Exponential: the density changes quickly just below the surface and levels off towards "
                        "the center.");
    def->enum_keys_map = &ConfigOptionEnum<AdaptiveInfillGradient>::get_enum_values();
    def->enum_values.push_back("linear");
    def->enum_values.push_back("quadratic");
    def->enum_values.push_back("exponential");
    def->enum_labels.push_back(L("Linear"));
    def->enum_labels.push_back(L("Quadratic"));
    def->enum_labels.push_back(L("Exponential"));
    def->mode       = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<AdaptiveInfillGradient>(AdaptiveInfillGradient::Linear));

    // Z-buckling bias optimization (experimental). Tightens the gyroid wave along the Z
    // (vertical) axis at low infill density to shorten the effective column length under
    // Z-axis compression. Filament use at the same `sparse_infill_density` setting is
    // preserved. No effect above ~30% density (formula clamps to no-op).
    def             = this->add("gyroid_optimized", coBool);
    def->label      = L("Z-buckling bias optimization (experimental)");
    def->category   = L("Strength");
    // xgettext:no-c-format, no-boost-format
    def->tooltip    = L("Tightens the gyroid wave along the Z (vertical) axis at low infill density "
                        "to shorten the effective vertical column length and improve Z-axis compression "
                        "buckling resistance. Filament use is preserved. No effect at ~30% sparse infill "
                        "density and above. Only applies when Sparse infill pattern is set to Gyroid.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("sparse_infill_pattern", coEnum);
    def->label = L("Sparse infill pattern");
    def->category = L("Strength");
    def->tooltip = L("This is the line pattern for internal sparse infill.");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("alignedrectilinear");
    def->enum_values.push_back("zigzag");
    def->enum_values.push_back("crosszag");
    def->enum_values.push_back("lockedzag");
    def->enum_values.push_back("line");
    def->enum_values.push_back("grid");
    def->enum_values.push_back("triangles");
    def->enum_values.push_back("tri-hexagon");
    def->enum_values.push_back("cubic");
    def->enum_values.push_back("adaptivecubic");
    def->enum_values.push_back("quartercubic");
    def->enum_values.push_back("supportcubic");
    def->enum_values.push_back("lightning");
    def->enum_values.push_back("honeycomb");
    def->enum_values.push_back("3dhoneycomb");
    def->enum_values.push_back("lateral-honeycomb");
    def->enum_values.push_back("lateral-lattice");
    def->enum_values.push_back("crosshatch");
    def->enum_values.push_back("gyroid");
    def->enum_values.push_back("tpmsd");
    def->enum_values.push_back("tpmsfk");
    def->enum_values.push_back("concentric");
    def->enum_values.push_back("hilbertcurve");
    def->enum_values.push_back("archimedeanchords");
    def->enum_values.push_back("octagramspiral");
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Aligned Rectilinear"));
    def->enum_labels.push_back(L("Zig Zag"));
    def->enum_labels.push_back(L("Cross Zag"));
    def->enum_labels.push_back(L("Locked Zag"));
    def->enum_labels.push_back(L("Line"));
    def->enum_labels.push_back(L("Grid"));
    def->enum_labels.push_back(L("Triangles"));
    def->enum_labels.push_back(L("Tri-hexagon"));
    def->enum_labels.push_back(L("Cubic"));
    def->enum_labels.push_back(L("Adaptive Cubic"));
    def->enum_labels.push_back(L("Quarter Cubic"));
    def->enum_labels.push_back(L("Support Cubic"));
    def->enum_labels.push_back(L("Lightning"));
    def->enum_labels.push_back(L("Honeycomb"));
    def->enum_labels.push_back(L("3D Honeycomb"));
    def->enum_labels.push_back(L("Lateral Honeycomb"));
    def->enum_labels.push_back(L("Lateral Lattice"));
    def->enum_labels.push_back(L("Cross Hatch"));
    def->enum_labels.push_back(L("Gyroid"));
    def->enum_labels.push_back(L("TPMS-D"));
    def->enum_labels.push_back(L("TPMS-FK"));
    def->enum_labels.push_back(L("Concentric"));
    def->enum_labels.push_back(L("Hilbert Curve"));
    def->enum_labels.push_back(L("Archimedean Chords"));
    def->enum_labels.push_back(L("Octagram Spiral"));
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipCrossHatch));

    def = this->add("sparse_infill_smooth_factor", coPercent);
    def->label = L("Sparse infill smooth factor");
    def->category = L("Strength");
    def->tooltip = L("Controls how strongly sparse infill corners are rounded. 0% keeps the original sharp path, "
                     "while 100% produces the largest possible curves between adjacent infill lines.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(0));

    def = this->add("top_surface_acceleration", coFloats);
    def->label = L("Top surface");
    def->category = L("Speed");
    def->tooltip = L("This is the acceleration of top surface infill. Using a lower value may improve top surface quality.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{500});

    def = this->add("outer_wall_acceleration", coFloats);
    def->label = L("Outer wall");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of outer wall: using a lower value can improve quality.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{500});

    def = this->add("inner_wall_acceleration", coFloats);
    def->label = L("Inner wall");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of inner walls.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{10000});

    def             = this->add("sparse_infill_acceleration", coFloatsOrPercents);
    def->label = L("Sparse infill");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of sparse infill. If the value is expressed as a percentage (e.g. 100%), it will be calculated based on the default acceleration.");
    def->sidetext = L(u8"mm/s² or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->ratio_over = "default_acceleration";
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("internal_solid_infill_acceleration", coFloatsOrPercents);
    def->label = L("Internal solid infill");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of internal solid infill. If the value is expressed as a percentage (e.g. 100%), it will be calculated based on the default acceleration.");
    def->sidetext = L(u8"mm/s² or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->ratio_over = "default_acceleration";
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("initial_layer_acceleration", coFloats);
    def->label = L("First layer");
    def->category = L("Speed");
    def->tooltip = L("This is the printing acceleration for the first layer. Using limited acceleration can improve build plate adhesion.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{300});

    def = this->add("accel_to_decel_enable", coBool);
    def->label = L("Enable accel_to_decel");
    def->category = L("Speed");
    def->tooltip = L("Klipper's max_accel_to_decel will be adjusted automatically.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));
    
    def = this->add("accel_to_decel_factor", coPercent);
    def->label = L("accel_to_decel");
    def->category = L("Speed");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Klipper's max_accel_to_decel will be adjusted to this % of acceleration.");
    def->sidetext = "%";
    def->min = 1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(50));
    
    def = this->add("default_jerk", coFloats);
    def->label = L("Default");
    def->category = L("Speed");
    def->tooltip = L("Default jerk.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def = this->add("default_junction_deviation", coFloats);
    def->label = L("Junction Deviation");
    def->category = L("Speed");
    def->tooltip = L("Marlin Firmware Junction Deviation (replaces the traditional XY Jerk setting).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0.f;
    def->max = 0.3f;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0.f});

    def = this->add("outer_wall_jerk", coFloats);
    def->label = L("Outer wall");
    def->category = L("Speed");
    def->tooltip = L("Jerk of outer walls.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{9});

    def = this->add("inner_wall_jerk", coFloats);
    def->label = L("Inner wall");
    def->category = L("Speed");
    def->tooltip = L("Jerk of inner walls.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{9});

    def = this->add("top_surface_jerk", coFloats);
    def->label = L("Top surface");
    def->category = L("Speed");
    def->nullable = true;
    def->tooltip = L("Jerk for top surface.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatsNullable{9});

    def = this->add("infill_jerk", coFloats);
    def->label = L("Infill");
    def->category = L("Speed");
    def->tooltip = L("Jerk for infill.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{9});

    def = this->add("initial_layer_jerk", coFloats);
    def->label = L("First layer");
    def->category = L("Speed");
    def->tooltip = L("Jerk for the first layer.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{9});

    def = this->add("travel_jerk", coFloats);
    def->label = L("Travel");
    def->category = L("Speed");
    def->tooltip = L("Jerk for travel.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{12});

    def = this->add("initial_layer_travel_jerk", coFloatsOrPercents);
    def->label = L("First layer travel");
    def->tooltip = L("Travel jerk of first layer.\nThe percentage value is relative to Travel Jerk.");
    def->sidetext = L("mm/s or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->ratio_over = "travel_jerk";
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("initial_layer_line_width", coFloatOrPercent);
    def->label = L("First layer");
    def->category = L("Quality");
    def->tooltip = L("Line width of the first layer. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    // Ported from Bambu Studio 2.9.2. Read for rack printers (handle_hotend_as_extruder) only.
    def = this->add("initial_layer_infill_line_width", coFloatOrPercent);
    def->label = L("First layer infill");
    def->category = L("Quality");
    def->tooltip = L("Line width of the infill of the first layer, including sparse infill, solid infill and top surface. "
                     "Walls, support and everything else of the first layer keep using the line width of the first layer. "
                     "Zero means to use the line width of the first layer.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    // Ported from Bambu Studio 2.9.2. Read for rack printers (handle_hotend_as_extruder) only.
    def = this->add("travel_short_distance_acceleration", coFloats);
    def->label = L("Short travel");
    def->category = L("Speed");
    def->tooltip = L("Acceleration of the travel moves to an outer wall that are shorter than the travel distance threshold of the retraction. "
                     "Lower values reduce ringing on sharp corners. Zero means to use the acceleration of the outer wall.");
    def->sidetext = L(u8"mm/s²");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("initial_layer_print_height", coFloat);
    def->label = L("First layer height");
    def->category = L("Quality");
    def->tooltip = L("Height of the first layer. Making the first layer height thicker can improve build plate adhesion.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.2));

    //def = this->add("adaptive_layer_height", coBool);
    //def->label = L("Adaptive layer height");
    //def->category = L("Quality");
    //def->tooltip = L("Enabling this option means the height of every layer except the first will be automatically calculated "
    //    "during slicing according to the slope of the model’s surface.\n"
    //    "Note that this option only takes effect if no prime tower is generated in current plate.");
    //def->set_default_value(new ConfigOptionBool(0));

    def = this->add("initial_layer_speed", coFloats);
    def->label = L("First layer");
    def->tooltip = L("This is the speed for the walls and brim of the first layer.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\" and, on outer walls, \"Max external volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{30});

    def = this->add("initial_layer_infill_speed", coFloats);
    def->label = L("First layer infill");
    def->tooltip = L("This is the speed for the first layer except for walls and brim, such as infill, gap fill and support.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{60.0});

    def = this->add("initial_layer_travel_speed", coFloatsOrPercents);
    def->label = L("First layer travel speed");
    def->tooltip = L("Travel speed of the first layer.");
    def->category = L("Speed");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "travel_speed";
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsOrPercentsNullable{FloatOrPercent(100, true)});

    def = this->add("slow_down_layers", coInt);
    def->label = L("Number of slow layers");
    def->tooltip = L("The first few layers are printed slower than normal. "
                     "The speed is gradually increased in a linear fashion over the specified number of layers.");
    def->category = L("Speed");
    def->sidetext = L("layers"); // ORCA add side text
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("nozzle_temperature_initial_layer", coInts);
    def->label = L("First layer");
    def->full_label = L("First layer nozzle temperature");
    def->tooltip = L("Nozzle temperature for printing the first layer with this filament");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts { 200 });

    def = this->add("full_fan_speed_layer", coInts);
    def->label = L("Full fan speed at layer");
    def->tooltip = L("Fan speed will be ramped up linearly from zero at layer \"close_fan_the_first_x_layers\" "
                  "to maximum at layer \"full_fan_speed_layer\". "
                  "\"full_fan_speed_layer\" will be ignored if lower than \"close_fan_the_first_x_layers\", in which case "
                  "the fan will be running at maximum allowed speed at layer \"close_fan_the_first_x_layers\" + 1.");
    def->sidetext = L("layer"); // ORCA add side text
    def->min = 0;
    def->max = 1000;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts { 0 });

    // ORCA: explicit override for the part cooling fan speed on the first printed layer.
    def = this->add("initial_layer_fan_speed", coInts);
    def->label = L("First layer fan speed");
    def->tooltip = L("Sets an exact fan speed for the first layer, overriding all other cooling settings. "
                     "Useful for protecting 3D-printed toolhead parts (e.g. Voron-style ABS/ASA ducts) from "
                     "a hot bed. A small amount of airflow cools the ducts down, without using full cooling that "
                     "may in certain conditions hurt first-layer adhesion."
                     "\nFrom the second layer onwards, normal cooling resumes."
                     "\nIf \"Full fan speed at layer\" is also set, the fan ramps smoothly from this value "
                     "on the first layer up to your target by the chosen layer."
                     "\nOnly available when \"No cooling for the first\" is 0."
                     "\nSet to -1 to disable it.");
    def->sidetext = "%";
    def->min = -1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts { -1 });

    def = this->add("support_material_interface_fan_speed", coInts);
    def->label = L("Support interface fan speed");
    def->tooltip = L("This part cooling fan speed is applied when printing support interfaces. Setting this parameter to a higher than regular speed "
                     "reduces the layer binding strength between supports and the supported part, making them easier to separate."
                    "\nSet to -1 to disable it."
                     "\nThis setting is overridden by disable_fan_first_layers.");
    def->sidetext = "%";
    def->min = -1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{ -1 });
    
    // ORCA: Add support for separate internal bridge fan speed control
    def = this->add("internal_bridge_fan_speed", coInts);
    def->label = L("Internal bridges fan speed");
    def->tooltip = L("The part cooling fan speed used for all internal bridges. Set to -1 to use the overhang fan speed settings instead.\n\n"
                     "Reducing the internal bridges fan speed, compared to your regular fan speed, can help reduce part warping due to excessive "
                     "cooling applied over a large surface for a prolonged period of time.");
    def->sidetext = "%";
    def->min = -1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{ -1 });
    
    def = this->add("ironing_fan_speed", coInts);
    def->label = L("Ironing fan speed");
    def->tooltip = L("This part cooling fan speed is applied when ironing. Setting this parameter to a lower than regular speed "
                     "reduces possible nozzle clogging due to the low volumetric flow rate, making the interface smoother."
                    "\nSet to -1 to disable it.");
    def->sidetext = "%";
    def->min = -1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInts{ -1 });

    // Filament ironing overrides
    def = this->add("filament_ironing_flow", coPercents);
    def->label = L("Ironing flow");
    def->category = L("Quality");
    def->tooltip = L("Filament-specific override for ironing flow. This allows you to customize the ironing flow "
                     "for each filament type. Too high value results in overextrusion on the surface.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionPercentsNullable{ ConfigOptionPercentsNullable::nil_value() });

    def = this->add("filament_ironing_spacing", coFloats);
    def->label = L("Ironing line spacing");
    def->category = L("Quality");
    def->tooltip = L("Filament-specific override for ironing line spacing. This allows you to customize the spacing "
                     "between ironing lines for each filament type.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{ ConfigOptionFloatsNullable::nil_value() });

    def = this->add("filament_ironing_inset", coFloats);
    def->label = L("Ironing inset");
    def->category = L("Quality");
    def->tooltip = L("Filament-specific override for ironing inset. This allows you to customize the distance to keep "
                     "from the edges when ironing for each filament type.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{ ConfigOptionFloatsNullable::nil_value() });

    def = this->add("filament_ironing_speed", coFloats);
    def->label = L("Ironing speed");
    def->category = L("Speed");
    def->tooltip = L("Filament-specific override for ironing speed. This allows you to customize the print speed "
                     "of ironing lines for each filament type.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{ ConfigOptionFloatsNullable::nil_value() });

    def = this->add("fuzzy_skin", coEnum);
    def->label = L("Fuzzy skin");
    def->category = L("Others");
    def->tooltip = L("This setting makes the toolhead randomly jitter while printing walls so that the surface has a rough textured look. This setting controls the fuzzy position.");
    def->enum_keys_map = &ConfigOptionEnum<FuzzySkinType>::get_enum_values();
    def->enum_values.push_back("none");
    def->enum_values.push_back("external");
    def->enum_values.push_back("hole");
    def->enum_values.push_back("all");
    def->enum_values.push_back("allwalls");
    def->enum_values.push_back("disabled_fuzzy");
    def->enum_labels.push_back(L("Painted only"));
    def->enum_labels.push_back(L("Contour"));
    def->enum_labels.push_back(L("Hole"));
    def->enum_labels.push_back(L("Contour and hole"));
    def->enum_labels.push_back(L("All walls"));
    def->enum_labels.push_back(L("Disabled"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinType>(FuzzySkinType::Disabled_fuzzy));

    def = this->add("fuzzy_skin_thickness", coFloat);
    def->label = L("Fuzzy skin thickness");
    def->category = L("Others");
    def->tooltip = L("The width of jittering: it\u2019s recommended to keep this lower than the outer wall line width.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 2;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("fuzzy_skin_point_distance", coFloat);
    def->label = L("Fuzzy skin point distance");
    def->category = L("Others");
    def->tooltip = L("The average distance between the random points introduced on each line segment.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0.01f; // point distance cannot be 0! Otherwise we get infinite loop + OOM due to infinite line division.
    def->max = 5.f;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(0.3f));

    def = this->add("fuzzy_skin_first_layer", coBool);
    def->label = L("Apply fuzzy skin to first layer");
    def->category = L("Others");
    def->tooltip = L("Whether to apply fuzzy skin on the first layer.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(0));

    def = this->add("fuzzy_skin_mode", coEnum);
    def->label = L("Fuzzy skin generator mode");
    def->category = L("Others");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Fuzzy skin generation mode. Works only with Arachne!\n"
                     "Displacement: Сlassic mode when the pattern is formed by shifting the nozzle sideways from the original path.\n"
                     "Extrusion: The mode when the pattern formed by the amount of extruded plastic. "
                     "This is the fast and straight algorithm without unnecessary nozzle shake that gives a smooth pattern. "
                     "But it is more useful for forming loose walls in the entire they array.\n"
                     "Combined: Joint mode [Displacement] + [Extrusion]. The appearance of the walls is similar to [Displacement] Mode, but it leaves no pores between the perimeters.\n\n"
                     "Attention! The [Extrusion] and [Combined] modes works only the fuzzy_skin_thickness parameter not more than the thickness of printed loop. "
                     "At the same time, the width of the extrusion for a particular layer should also not be below a certain level. "
                     "It is usually equal 15-25% of a layer height. Therefore, the maximum fuzzy skin thickness with a perimeter width of 0.4 mm and a layer height of 0.2 mm will be 0.4-(0.2*0.25)=±0.35mm! "
                     "If you enter a higher parameter than this, the error Flow::spacing() will displayed, and the model will not be sliced. You can choose this number until this error is repeated." );
    def->enum_keys_map = &ConfigOptionEnum<FuzzySkinMode>::get_enum_values();
    def->enum_values.push_back("displacement");
    def->enum_values.push_back("extrusion");
    def->enum_values.push_back("combined");
    def->enum_labels.push_back(L("Displacement"));
    def->enum_labels.push_back(L("Extrusion"));
    def->enum_labels.push_back(L("Combined"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<FuzzySkinMode>(FuzzySkinMode::Displacement));

    def = this->add("fuzzy_skin_noise_type", coEnum);
    def->label = L("Fuzzy skin noise type");
    def->category = L("Others");
    def->tooltip = L("Noise type to use for fuzzy skin generation:\n"
                     "Classic: Classic uniform random noise.\n"
                     "Perlin: Perlin noise, which gives a more consistent texture.\n"
                     "Billow: Similar to perlin noise, but clumpier.\n"
                     "Ridged Multifractal: Ridged noise with sharp, jagged features. Creates marble-like textures.\n"
                     "Voronoi: Divides the surface into voronoi cells, and displaces each one by a random amount. Creates a patchwork texture.\n"
                     "Ripple: Uniform ripple pattern that ripples left and right of the original path. Repeating pattern, woven appearance.");
    def->enum_keys_map = &ConfigOptionEnum<NoiseType>::get_enum_values();
    def->enum_values.push_back("classic");
    def->enum_values.push_back("perlin");
    def->enum_values.push_back("billow");
    def->enum_values.push_back("ridgedmulti");
    def->enum_values.push_back("voronoi");
    def->enum_values.push_back("ripple");
    def->enum_labels.push_back(L("Classic"));
    def->enum_labels.push_back(L("Perlin"));
    def->enum_labels.push_back(L("Billow"));
    def->enum_labels.push_back(L("Ridged Multifractal"));
    def->enum_labels.push_back(L("Voronoi"));
    def->enum_labels.push_back(L("Ripple"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<NoiseType>(NoiseType::Classic));

    def = this->add("fuzzy_skin_scale", coFloat);
    def->label = L("Fuzzy skin feature size");
    def->category = L("Others");
    def->tooltip = L("The base size of the coherent noise features, in mm. Higher values will result in larger features.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0.1f;
    def->max = 500;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("fuzzy_skin_octaves", coInt);
    def->label = L("Fuzzy Skin Noise Octaves");
    def->category = L("Others");
    def->tooltip = L("The number of octaves of coherent noise to use. Higher values increase the detail of the noise, but also increase computation time.");
    def->min = 1;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(4));

    def = this->add("fuzzy_skin_persistence", coFloat);
    def->label = L("Fuzzy skin noise persistence");
    def->category = L("Others");
    def->tooltip = L("The decay rate for higher octaves of the coherent noise. Lower values will result in smoother noise.");
    def->min = 0.01f;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("fuzzy_skin_ripples_per_layer", coInt);
    def->label = L("Number of ripples per layer");
    def->category = L("Others");
    def->tooltip  = L("Controls how many full cycles of ripples will be added per layer.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(15));

    def = this->add("fuzzy_skin_ripple_offset", coPercent);
    def->label = L("Ripple offset");
    def->category = L("Others");
    def->tooltip = L("Shifts the ripple phase forward along the print path by the specified percentage of a wavelength each layer period.\n"
                     "- 0% keeps every layer identical.\n"
                     "- 50% shifts the pattern by half a wavelength, effectively inverting the phase.\n"
                     "- 100% shifts the pattern by a full wavelength, returning to the original phase.\n\n"
                     "The shift is applied once every number of layers set by Layers between ripple offset, so layers within the same group are printed identically.");
    def->min = 0;
    def->max = 100;
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(50));

    def = this->add("fuzzy_skin_layers_between_ripple_offset", coInt);
    def->label = L("Layers between ripple offset");
    def->category = L("Others");
    def->tooltip = L("Specifies how many consecutive layers share the same ripple phase before the offset is applied.\n"
                     "For example:\n"
                     "- 1 = Layer 1 is printed with the base ripple pattern, then layer 2 is shifted by the configured offset, then layer 3 returns to the base pattern, and so on.\n"
                     "- 3 = Layers 1 to 3 are printed with the base ripple pattern, then layers 4 to 6 are shifted by the configured offset, then layers 7 to 9 return to the base pattern, etc.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("filter_out_gap_fill", coFloat);
    def->label = L("Filter out tiny gaps");
    def->category = L("Layers and Perimeters");
    def->tooltip = L("Don't print gap fill with a length is smaller than the threshold specified (in mm). This setting applies to top, "
                     "bottom and solid infill and, if using the classic perimeter generator, to wall gap fill.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));
    
    def = this->add("gap_infill_speed", coFloats);
    def->label = L("Gap infill");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for gap infill. Gaps usually have irregular line width and should be printed more slowly.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{30});

    // BBS
    def          = this->add("precise_z_height", coBool);
    def->label   = L("Precise Z height");
    def->category = L("Quality");
    def->tooltip = L("Enable this to get precise Z height of object after slicing. "
                     "It will get the precise object height by fine-tuning the layer heights of the last few layers. "
                     "Note that this is an experimental parameter.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(0));

    // BBS
    def = this->add("enable_arc_fitting", coEnum);
    def->label = L("Arc fitting");
    def->tooltip = L("Fit G2 and G3 arc moves to the toolpaths. Walls and surfaces are fitted within the resolution, while "
                     "sparse infill, supports and the wipe tower use fixed tolerances.\n"
                     " - Disabled: only straight G1 moves are used.\n"
                     " - Enabled: arcs are fitted to all toolpaths.\n"
                     " - Sparse infill only: arcs are fitted to the sparse infill only, which shortens the G-code of "
                     "curved infill patterns without affecting the walls and surfaces.\n\n"
                     "Note: For Klipper machines, Disabled is recommended. Klipper splits arcs back into line segments, "
                     "which lowers the surface quality and can increase the print time.");
    def->enum_keys_map = &ConfigOptionEnum<ArcFittingMode>::get_enum_values();
    def->enum_values.push_back("disabled");
    def->enum_values.push_back("enabled");
    def->enum_values.push_back("sparse_infill");
    def->enum_labels.push_back(L("Disabled"));
    def->enum_labels.push_back(L("Enabled"));
    def->enum_labels.push_back(L("Sparse infill only"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<ArcFittingMode>(ArcFittingMode::Disabled));
    // BBS
    def = this->add("gcode_add_line_number", coBool);
    def->label = L("Add line number");
    def->tooltip = L("Enable this to add line number(Nx) at the beginning of each G-code line.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(0));

    // BBS
    def = this->add("scan_first_layer", coBool);
    def->label = L("Scan first layer");
    def->tooltip = L("Enable this to allow the camera on the printer to check the quality of the first layer.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    // Orca
    def = this->add("enable_power_loss_recovery", coEnum);
    def->label = L("Power Loss Recovery");
    def->tooltip = L("Choose how to control power loss recovery. When set to Printer configuration, the slicer will not emit power loss recovery G-code and will leave the printer's configuration unchanged. Applicable to Bambu Lab or Marlin 2 firmware based printers.");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<PowerLossRecoveryMode>::get_enum_values();
    def->enum_values.push_back("printer_configuration");
    def->enum_values.push_back("enable");
    def->enum_values.push_back("disable");
    def->enum_labels.push_back(L("Printer configuration"));
    def->enum_labels.push_back(L("Enable"));
    def->enum_labels.push_back(L("Disable"));
    def->set_default_value(new ConfigOptionEnum<PowerLossRecoveryMode>(PowerLossRecoveryMode::PrinterConfiguration));

    //BBS
    // def = this->add("spaghetti_detector", coBool);
    // def->label = L("Enable spaghetti detector");
    // def->tooltip = L("Enable the camera on printer to check spaghetti.");
    // def->mode = comSimple;
    // def->set_default_value(new ConfigOptionBool(false));

    def = this->add("nozzle_type", coEnums);
    def->label = L("Nozzle type");
    def->tooltip = L("The metallic material of the nozzle: This determines the abrasive resistance of the nozzle and what kind of filament can be printed.");
    def->enum_keys_map = &ConfigOptionEnum<NozzleType>::get_enum_values();
    def->enum_values.push_back("undefine");
    def->enum_values.push_back("hardened_steel");
    def->enum_values.push_back("stainless_steel");
    def->enum_values.push_back("tungsten_carbide");
    def->enum_values.push_back("brass");
    def->enum_labels.push_back(L("Undefined"));
    def->enum_labels.push_back(L("Hardened steel"));
    def->enum_labels.push_back(L("Stainless steel"));
    def->enum_labels.push_back(L("Tungsten carbide"));
    def->enum_labels.push_back(L("Brass"));
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionEnumsGenericNullable({ ntUndefine }));


    def                = this->add("nozzle_hrc", coInt);
    def->label         = L("Nozzle HRC");
    def->tooltip       = L("The nozzle\'s hardness. Zero means no checking for nozzle hardness during slicing.");
    def->sidetext      = L("HRC");
    def->min           = 0;
    def->max           = 500;
    def->mode          = comDevelop;
    def->set_default_value(new ConfigOptionInt{0});

    def = this->add("printer_structure", coEnum);
    def->label = L("Printer structure");
    def->tooltip = L("The physical arrangement and components of a printing device.");
    def->enum_keys_map = &ConfigOptionEnum<PrinterStructure>::get_enum_values();
    def->enum_values.push_back("undefine");
    def->enum_values.push_back("corexy");
    def->enum_values.push_back("i3");
    def->enum_values.push_back("hbot");
    def->enum_values.push_back("delta");
    def->enum_labels.push_back(L("Undefined"));
    def->enum_labels.push_back(L("CoreXY"));
    def->enum_labels.push_back(L("I3"));
    def->enum_labels.push_back(L("Hbot"));
    def->enum_labels.push_back(L("Delta"));
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnum<PrinterStructure>(psUndefine));

    def = this->add("best_object_pos", coPoint);
    def->label = L("Best object position");
    def->tooltip = L("Best auto arranging position in range [0,1] w.r.t. bed shape.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPoint(Vec2d(0.5, 0.5)));

    def = this->add("auxiliary_fan", coBool);
    def->label = L("Auxiliary part cooling fan");
    def->tooltip = L("Enable this option if machine has auxiliary part cooling fan.\nG-code command: M106 P2 S(0-255).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    // The P3C has a second auxiliary fan, fan 10, that has to run with the auxiliary fan.
    def = this->add("sync_auxiliary_fan_to_second_fan", coBool);
    def->label = L("Sync auxiliary fan to second fan");
    def->tooltip = L("Enable this if the printer has a second auxiliary part cooling fan that should use the same speed as the auxiliary fan.\nG-code command: M106 P10 S(0-255).");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("fan_direction", coEnum);
    def->label = L("Fan direction");
    def->tooltip = L("Cooling fan direction of the printer");
    def->enum_keys_map = &ConfigOptionEnum<FanDirection>::get_enum_values();
    def->enum_values.push_back("undefine");
    def->enum_values.push_back("left");
    def->enum_values.push_back("right");
    def->enum_values.push_back("both");
    def->enum_labels.push_back(L("Undefined"));
    def->enum_labels.push_back(L("Left"));
    def->enum_labels.push_back(L("Right"));
    def->enum_labels.push_back(L("Both"));
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnum<FanDirection>(fdUndefine));

    def = this->add("fan_speedup_time", coFloat);
	// Label is set in Tab.cpp in the Line object.
    //def->label = L("Fan speed-up time");
    def->tooltip = L("Start the fan this number of seconds earlier than its target start time (you can use fractional seconds)."
        " It assumes infinite acceleration for this time estimation, and will only take into account G1 and G0 moves (arc fitting"
        " is unsupported)."
        "\nIt won't move fan commands from custom G-code (they act as a sort of 'barrier')."
        "\nIt won't move fan commands into the start G-code if the 'only custom start G-code' is activated."
        "\nUse 0 to deactivate.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("fan_speedup_overhangs", coBool);
    def->label = L("Only overhangs");
    def->tooltip = L("Will only take into account the delay for the cooling of overhangs.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("fan_kickstart", coFloat);
    def->label = L("Fan kick-start time");
    def->tooltip = L("Emit a max fan speed command for this amount of seconds before reducing to target speed to kick-start the cooling fan."
                    "\nThis is useful for fans where a low PWM/power may be insufficient to get the fan started spinning from a stop, or to "
                    "get the fan up to speed faster."
                    "\nSet to 0 to deactivate.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    // ORCA: minimum non-zero part cooling fan speed.
    def = this->add("part_cooling_fan_min_pwm", coInt);
    def->label = L("Minimum non-zero part cooling fan speed");
    def->tooltip = L("Some part-cooling fans cannot start spinning when commanded below a certain PWM duty cycle. "
                     "When set above 0, any non-zero part-cooling fan command will be raised to at least this percentage "
                     "so the fan reliably starts. A fan command of 0 (fan off) is always honoured exactly. "
                     "This clamp is applied after every other fan calculation (first-layer ramp, layer-time interpolation, "
                     "overhang/bridge/support-interface/ironing overrides), so scaling still operates within the range "
                     "[this value, 100%]."
                     "\nIf your firmware already disables the fan below a threshold (for example Klipper's "
                     "[fan] off_below: 0.10 shuts the fan off whenever the commanded duty cycle is below 10%), "
                     "this option and the firmware threshold should ideally be set to the same value. Matching them "
                     "(e.g. off_below: 0.10 in Klipper and 10% here) guarantees the slicer never emits a non-zero "
                     "value that the firmware would silently drop, and the fan never receives a value below the one "
                     "you know it can actually spool at."
                     "\nSet to 0 to deactivate.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));


    def = this->add("time_cost", coFloat);
    def->label = L("Time cost");
    def->tooltip = L("The printer cost per hour.");
    def->sidetext = L("money/h");
    def->min     = 0;
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    // Orca: may remove this option later
    def =this->add("support_chamber_temp_control",coBool);
    def->label=L("Support controlling chamber temperature");
    def->tooltip=L("This option is enabled if the machine supports controlling the chamber temperature\nG-code command: M141 S(0-255)");
    def->mode=comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));
    def->readonly=false;

    def =this->add("support_air_filtration",coBool);
    def->label=L("Support air filtration");
    def->tooltip=L("Enable this if the printer supports air filtration\nG-code command: M106 P3 S(0-255)");
    def->mode=comDevelop;
    def->set_default_value(new ConfigOptionBool(true));

    // Printer capability flag: switches the accessory UI between air filtration and the cooling filter.
    def = this->add("support_cooling_filter", coBool);
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("cooling_filter_enabled", coBool);
    def->label = L("Use cooling filter");
    def->tooltip = L("Enable this if the printer supports a cooling filter");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("gcode_flavor", coEnum);
    def->label = L("G-code flavor");
    def->tooltip = L("What kind of G-code the printer is compatible with.");
    def->enum_keys_map = &ConfigOptionEnum<GCodeFlavor>::get_enum_values();
    def->enum_values.push_back("marlin");
    def->enum_values.push_back("klipper");
    def->enum_values.push_back("reprapfirmware");
    def->enum_values.push_back("repetier");
    def->enum_values.push_back("marlin2");
    //def->enum_values.push_back("reprap");
    //def->enum_values.push_back("teacup");
    //def->enum_values.push_back("makerware");
    //def->enum_values.push_back("sailfish");
    //def->enum_values.push_back("mach3");
    //def->enum_values.push_back("machinekit");
    //def->enum_values.push_back("smoothie");
    //def->enum_values.push_back("no-extrusion");
    def->enum_labels.push_back(L("Marlin (legacy)"));
    def->enum_labels.push_back(L("Klipper"));
    def->enum_labels.push_back("RepRapFirmware");
    def->enum_labels.push_back("Repetier");
    def->enum_labels.push_back("Marlin 2");
    //def->enum_labels.push_back("RepRap/Sprinter");
    //def->enum_labels.push_back("Teacup");
    //def->enum_labels.push_back("MakerWare (MakerBot)");
    //def->enum_labels.push_back("Sailfish (MakerBot)");
    //def->enum_labels.push_back("Mach3/LinuxCNC");
    //def->enum_labels.push_back("Machinekit");
    //def->enum_labels.push_back("Smoothie");
    //def->enum_labels.push_back(L("No extrusion"));
    def->mode = comAdvanced;
    def->readonly = false;
    def->set_default_value(new ConfigOptionEnum<GCodeFlavor>(gcfMarlinLegacy));

    def = this->add("gcode_skip_config_block", coBool);
    def->label = L("Skip G-code config block");
    def->tooltip = L("Do not write the CONFIG_BLOCK (slicer configuration key/value pairs) into the G-code file. "
                   "This can help with printers whose firmware crashes when parsing these comment lines "
                   "(e.g. Anycubic go-klipper).\n\nNote: the G-code file will no longer contain slicer settings, "
                   "so importing it back into OrcaSlicer will not restore the configuration.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def          = this->add("pellet_modded_printer", coBool);
    def->label   = L("Pellet Modded Printer");
    def->tooltip = L("Enable this option if your printer uses pellets instead of filaments.");
    def->mode    = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_multi_bed_types", coBool);
    def->label = L("Support multi bed types");
    def->tooltip = L("Enable this option if you want to use multiple bed types.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("gcode_label_objects", coBool);
    def->label = L("Label objects");
    def->tooltip = L("Enable this to add comments into the G-code labeling print moves with what object they belong to,"
                   " which is useful for the Octoprint CancelObject plug-in.\n\nThis setting is NOT compatible with "
                   "Single Extruder Multi Material setup and Wipe into Object / Wipe into Infill.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(1));

    def = this->add("exclude_object", coBool);
    def->label = L("Exclude objects");
    def->tooltip = L("Enable this option to add EXCLUDE OBJECT command in G-code.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("exclude_object_tolerance", coFloat);
    def->label = L("Outline tolerance");
    def->tooltip = L("Maximum deviation of the object outline written to EXCLUDE_OBJECT_DEFINE from the "
                     "original outline. Larger values give fewer points, which helps firmware that stalls "
                     "while parsing G-code with many objects. 0 keeps every point.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 5;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("gcode_overhangs", coBool);
    def->label = L("Overhang metadata");
    def->tooltip = L("Write overhang data to the G-code only for walls, top and bottom surfaces, and external bridges. This enables the Overhang view in Preview. Printer commands are unchanged, but slicing can take longer and the G-code can be larger.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("gcode_comments", coBool);
    def->label = L("Verbose G-code");
    def->tooltip = L("Enable this to get a commented G-code file, with each line explained by a descriptive text.\n\n"
                   "If you print from SD card, the additional weight of the file could make your firmware "
                   "slow down.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(0));

    def = this->add("high_precision_gcode", coBool);
    def->label = L("High precision G-code (experimental)");
    def->tooltip = L("Write X, Y, Z, I and J with 4 decimal places instead of 3, and E with 6 instead of 5, to reduce "
                     "rounding errors in the G-code. With relative E distances, the rounding error of each move is also "
                     "carried over to the next one. Supports are removed after printing, so they keep the standard "
                     "precision. This may help stabilize extrusion with small nozzles (e.g. 0.2 mm) and "
                     "thin layers (e.g. 0.08 mm or less), where each move extrudes so little material that rounding errors "
                     "matter most. The effect depends strongly on how well the rest of the settings are tuned and may be hard "
                     "to notice unless the print profile is well calibrated.\n\nThe G-code file becomes about 10 percent larger, "
                     "which may slow down printers that parse G-code slowly.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    //BBS
    def = this->add("infill_combination", coBool);
    def->label = L("Infill combination");
    def->category = L("Strength");
    def->tooltip = L("Automatically combine sparse infill of several layers to print together in order to reduce time. Walls are still printed with original layer height.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("infill_shift_step", coFloat);
    def->label    = L("Infill shift step");
    def->category = L("Strength");
    def->tooltip  = L("This parameter adds a slight displacement to each layer of infill to create a cross texture.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->max      = 10;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.4));

    //Orca
    def           = this->add("sparse_infill_rotate_template", coString);
    def->label    = L("Sparse infill rotation template");
    def->category = L("Strength");
    def->tooltip  = L("Rotate the sparse infill direction per layer using a template of angles. "
                      "Enter comma-separated degrees (e.g., '0,30,60,90'). "
                      "Angles are applied in order by layer and repeat when the list ends.\n\n"
                      "Advanced syntax is supported: '+5' rotates +5° every layer; '+5#5' rotates +5° every 5 layers. See the Wiki for details.\n\n"
                      "When a template is set, the standard infill direction setting is ignored.\n\n"
                      "Note: some infill patterns (e.g., Gyroid) control rotation themselves; use with care.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    //Orca
    def           = this->add("solid_infill_rotate_template", coString);
    def->label    = L("Solid infill rotation template");
    def->category = L("Strength");
    def->tooltip  = L("This parameter adds a rotation of solid infill direction to each layer according to the specified template. "
                      "The template is a comma-separated list of angles in degrees, e.g. '0,90'. "
                      "The first angle is applied to the first layer, the second angle to the second layer, and so on. "
                      "If there are more layers than angles, the angles will be repeated.\n\nNote that not all solid infill patterns support rotation.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def           = this->add("skeleton_infill_density", coPercent);
    def->label    = L("Skeleton infill density");
    def->category = L("Strength");
    def->tooltip  = L("The remaining part of the model contour after removing a certain depth from the surface is called the skeleton. "
                      "This parameter is used to adjust the density of this section. "
                      "When two regions have the same sparse infill settings but different skeleton densities, their skeleton areas will develop overlapping sections. "
                      "Default is as same as infill density.");
    def->sidetext = "%";
    def->min      = 0;
    def->max      = 100;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(25));

    def           = this->add("skin_infill_density", coPercent);
    def->label    = L("Skin infill density");
    def->category = L("Strength");
    def->tooltip  = L("The portion of the model's outer surface within a certain depth range is called the skin. "
                      "This parameter is used to adjust the density of this section. "
                      "When two regions have the same sparse infill settings but different skin densities, this area will not be split into two separate regions. "
                      "Default is as same as infill density.");
    def->sidetext = "%";
    def->min  = 0;
    def->max  = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(25));

    def           = this->add("skin_infill_depth", coFloat);
    def->label    = L("Skin infill depth");
    def->category = L("Strength");
    def->tooltip  = L("The parameter sets the depth of skin.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->max      = 100;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.0));

    def           = this->add("infill_lock_depth", coFloat);
    def->label    = L("Infill lock depth");
    def->category = L("Strength");
    def->tooltip  = L("The parameter sets the overlapping depth between the interior and skin.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->max      = 100;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def           = this->add("skin_infill_line_width", coFloatOrPercent);
    def->label    = L("Skin line width");
    def->category = L("Strength");
    def->tooltip  = L("Adjust the line width of the selected skin paths.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->ratio_over = "nozzle_diameter";
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100, true));

    def           = this->add("skeleton_infill_line_width", coFloatOrPercent);
    def->label    = L("Skeleton line width");
    def->category = L("Strength");
    def->tooltip  = L("Adjust the line width of the selected skeleton paths.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->ratio_over = "nozzle_diameter";
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100, true));

    def           = this->add("symmetric_infill_y_axis", coBool);
    def->label    = L("Symmetric infill Y axis");
    def->category = L("Strength");
    def->tooltip  = L("If the model has two parts that are symmetric about the Y axis,"
                      " and you want these parts to have symmetric textures, please click this option on one of the parts.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("infill_complete_top", coBool);
    def->label    = L("Fill pattern tops");
    def->category = L("Strength");
    def->tooltip  = L("Choose this option if you want to completely fill in the tops of the infill pattern");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));
    
    // Orca: max layer height for combined infill
    def = this->add("infill_combination_max_layer_height", coFloatOrPercent);
    def->label = L("Infill combination - Max layer height");
    def->category = L("Strength");
    def->tooltip = L("Maximum layer height for the combined sparse infill.\n\n"
                     "Set it to 0 or 100% to use the nozzle diameter (for maximum reduction in print time) or a value of ~80% to maximize sparse infill strength.\n\n"
                     "The number of layers over which infill is combined is derived by dividing this value with the layer height and rounded down to the nearest decimal.\n\n"
                     "Use either absolute mm values (eg. 0.32mm for a 0.4mm nozzle) or % values (eg 80%). This value must not be larger "
                     "than the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100., true));

    // BBS
    def          = this->add("enable_wrapping_detection", coBool);
    def->label   = L("Enable clumping detection");
    def->tooltip = L("Enable clumping detection");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("wrapping_detection_layers", coInt);
    def->label    = L("Clumping detection layers");
    def->tooltip  = L("Clumping detection layers.");
    def->min      = 0;
    def->mode     = comDevelop;
    def->set_default_value(new ConfigOptionInt(20));

    def = this->add("wrapping_exclude_area", coPoints);
    def->label   = L("Probing exclude area of clumping");
    def->tooltip = L("Probing exclude area of clumping.");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionPoints());

    def           = this->add("lateral_lattice_angle_1", coFloat);
    def->label    = L("Lateral lattice angle 1");
    def->category = L("Strength");
    def->tooltip  = L("The angle of the first set of Lateral lattice elements in the Z direction. Zero is vertical.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = -75;
    def->max      = 75;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-45));

    def           = this->add("lateral_lattice_angle_2", coFloat);
    def->label    = L("Lateral lattice angle 2");
    def->category = L("Strength");
    def->tooltip  = L("The angle of the second set of Lateral lattice elements in the Z direction. Zero is vertical.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = -75;
    def->max      = 75;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45));

    def           = this->add("infill_overhang_angle", coFloat);
    def->label    = L("Infill overhang angle");
    def->category = L("Strength");
    def->tooltip  = L("The angle of the infill angled lines. 60° will result in a pure honeycomb.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 15;
    def->max      = 75;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(60));

    def           = this->add("lightning_overhang_angle", coFloat);
    def->label    = L("Lightning overhang angle");
    def->category = L("Strength");
    def->tooltip  = L("Maximum overhang angle for Lightning infill support propagation.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 5;
    def->max      = 85;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(45));

    def           = this->add("lightning_prune_angle", coFloat);
    def->label    = L("Prune angle");
    def->category = L("Strength");
    def->tooltip  = L("Controls how aggressively short or unsupported Lightning branches are pruned.\n"
                      "This angle is converted internally to a per-layer distance.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 5;
    def->max      = 85;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(45));

    def           = this->add("lightning_straightening_angle", coFloat);
    def->label    = L("Straightening angle");
    def->category = L("Strength");
    def->tooltip  = L("Maximum straightening angle used to simplify Lightning branches.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 5;
    def->max      = 85;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(45));

    auto def_infill_anchor_min = def = this->add("infill_anchor", coFloatOrPercent);
    def->label = L("Sparse infill anchor length");
    def->category = L("Strength");
    def->tooltip = L("Connect an infill line to an internal perimeter with a short segment of an additional perimeter. "
                     "If expressed as percentage (example: 15%) it is calculated over infill extrusion width. "
                     "Orca Slicer tries to connect two close infill lines to a short perimeter segment. If no such perimeter segment "
                     "shorter than infill_anchor_max is found, the infill line is connected to a perimeter segment at just one side "
                     "and the length of the perimeter segment taken is limited to this parameter, but no longer than anchor_length_max.\n"
                     "Set this parameter to zero to disable anchoring perimeters connected to a single infill line.");
    def->sidetext = L("mm or %");
    def->ratio_over = "sparse_infill_line_width";
    def->max_literal = 1000;
    def->gui_type = ConfigOptionDef::GUIType::f_enum_open;
    def->enum_values.push_back("0");
    def->enum_values.push_back("1");
    def->enum_values.push_back("2");
    def->enum_values.push_back("5");
    def->enum_values.push_back("10");
    def->enum_values.push_back("1000");
    def->enum_labels.push_back(L("0 (no open anchors)"));
    def->enum_labels.push_back("1 mm");
    def->enum_labels.push_back("2 mm");
    def->enum_labels.push_back("5 mm");
    def->enum_labels.push_back("10 mm");
    def->enum_labels.push_back(L("1000 (unlimited)"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(400, true));

    def = this->add("infill_anchor_max", coFloatOrPercent);
    def->label = L("Maximum length of the infill anchor");
    def->category = L("Strength");
    def->tooltip = L("Connect an infill line to an internal perimeter with a short segment of an additional perimeter. "
                     "If expressed as percentage (example: 15%) it is calculated over infill extrusion width. "
                     "Orca Slicer tries to connect two close infill lines to a short perimeter segment. If no such perimeter segment "
                     "shorter than this parameter is found, the infill line is connected to a perimeter segment at just one side "
                     "and the length of the perimeter segment taken is limited to infill_anchor, but no longer than this parameter.\n"
                     "If set to 0, the old algorithm for infill connection will be used, it should create the same result as with 1000 & 0.");
    def->sidetext    = def_infill_anchor_min->sidetext;
    def->ratio_over  = def_infill_anchor_min->ratio_over;
    def->gui_type    = def_infill_anchor_min->gui_type;
    def->enum_values = def_infill_anchor_min->enum_values;
    def->max_literal = def_infill_anchor_min->max_literal;
    def->enum_labels.push_back(L("0 (Simple connect)"));
    def->enum_labels.push_back("1 mm");
    def->enum_labels.push_back("2 mm");
    def->enum_labels.push_back("5 mm");
    def->enum_labels.push_back("10 mm");
    def->enum_labels.push_back(L("1000 (unlimited)"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(20, false));

    def = this->add("sparse_infill_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Infill");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print internal sparse infill.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("sparse_infill_line_width", coFloatOrPercent);
    def->label = L("Sparse infill");
    def->category = L("Quality");
    def->tooltip = L("Line width of internal sparse infill. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("infill_wall_overlap", coPercent);
    def->label = L("Infill/wall overlap");
    def->category = L("Strength");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("This allows the infill area to be enlarged slightly to overlap with walls for better bonding. The percentage value is relative to the inner wall line width. Set this value to ~10-15% to minimize potential over extrusion and accumulation of material resulting in rough top surfaces.");
    def->sidetext = "%";
    def->ratio_over = "inner_wall_line_width";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(15));
    
    def = this->add("top_bottom_infill_wall_overlap", coPercent);
    def->label = L("Top/Bottom solid infill/wall overlap");
    def->category = L("Strength");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Top solid infill area is enlarged slightly to overlap with wall for better bonding "
                     "and to minimize the appearance of pinholes where the top infill meets the walls. "
                     "A value of 25-30% is a good starting point, minimizing the appearance of pinholes. "
                     "The percentage value is relative to the inner wall line width.");
    def->sidetext = "%";
    def->ratio_over = "inner_wall_line_width";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(25));

    def = this->add("sparse_infill_speed", coFloats);
    def->label = L("Sparse infill");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for internal sparse infill.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{100});

    def = this->add("inherits", coString);
    def->label = L("Inherits profile");
    def->tooltip = L("Name of parent profile.");
    def->full_width = true;
    def->height = 5;
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    // The following value is to be stored into the project file (AMF, 3MF, Config ...)
    // and it contains a sum of "inherits" values over the print and filament profiles.
    def = this->add("inherits_group", coStrings);
    def->set_default_value(new ConfigOptionStrings());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("interface_shells", coBool);
    def->label = L("Interface shells");
    def->tooltip = L("Force the generation of solid shells between adjacent materials/volumes. "
                  "Useful for multi-extruder prints with translucent materials or manual soluble "
                  "support material.");
    def->category = L("Quality");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("mmu_segmented_region_max_width", coFloat);
    def->label    = L("Maximum width of a segmented region");
    def->tooltip  = L("How far the color painted on a side surface reaches into the model, measured from the outer surface. "
                      "Set to 0 to let the color reach the middle of the model.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def           = this->add("mmu_segmented_region_interlocking_depth", coFloat);
    def->label    = L("Interlocking depth of a segmented region");
    def->tooltip  = L("Interlocking depth of a segmented region. On every other layer, the segmented region "
                    "is limited to this depth. It will be ignored if \"interlocking_beam\" is enabled. "
                    "Zero disables this feature.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation 
    def->min      = 0;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def           = this->add("interlocking_beam", coBool);
    def->label    = L("Use beam interlocking");
    def->tooltip  = L("Generate interlocking beam structure at the locations where different filaments touch. This improves the adhesion between filaments, especially models printed in different materials.");
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("interlocking_beam_width", coFloat);
    def->label    = L("Interlocking beam width");
    def->tooltip  = L("The width of the interlocking structure beams.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0.01;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.8));

    def           = this->add("interlocking_orientation", coFloat);
    def->label    = L("Interlocking direction");
    def->tooltip  = L("Orientation of interlock beams.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 0;
    def->max      = 360;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(22.5));

    def           = this->add("interlocking_beam_layer_count", coInt);
    def->label    = L("Interlocking beam layers");
    def->tooltip  = L("The height of the beams of the interlocking structure, measured in number of layers. Less layers is stronger, but more prone to defects.");
    def->min      = 1;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def           = this->add("interlocking_depth", coInt);
    def->label    = L("Interlocking depth");
    def->tooltip  = L("The distance from the boundary between filaments to generate interlocking structure, measured in cells. Too few cells will result in poor adhesion.");
    def->min      = 1;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def           = this->add("interlocking_boundary_avoidance", coInt);
    def->label    = L("Interlocking boundary avoidance");
    def->tooltip  = L("The distance from the outside of a model where interlocking structures will not be generated, measured in cells.");
    def->min      = 0;
    def->category = L("Advanced");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    // ORCA: special flag for flow rate calibration
    def           = this->add("calib_flowrate_topinfill_special_order", coBool);
    def->mode     = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("ironing_type", coEnum);
    def->label = L("Ironing type");
    def->category = L("Quality");
    def->tooltip = L("Ironing uses a small flow to print at the same height of a surface to make flat surfaces smoother. This setting controls which layers are being ironed.");
    def->enum_keys_map = &ConfigOptionEnum<IroningType>::get_enum_values();
    def->enum_values.push_back("no ironing");
    def->enum_values.push_back("top");
    def->enum_values.push_back("topmost");
    def->enum_values.push_back("solid");
    def->enum_labels.push_back(L("No ironing"));
    def->enum_labels.push_back(L("All top surfaces"));
    def->enum_labels.push_back(L("Topmost surface only"));
    def->enum_labels.push_back(L("All solid layers"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<IroningType>(IroningType::NoIroning));

    def                = this->add("ironing_pattern", coEnum);
    def->label         = L("Ironing Pattern");
    def->tooltip       = L("The pattern that will be used when ironing.");
    def->category      = L("Quality");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("concentric");
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Concentric"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipRectilinear));
    
    def = this->add("ironing_flow", coPercent);
    def->label = L("Ironing flow");
    def->category = L("Quality");
    def->tooltip = L("This is the amount of material to be extruded during ironing. It is relative to the flow of normal layer height. Too high a value will result in overextrusion on the surface.");
    def->sidetext = "%";
    def->ratio_over = "layer_height";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(10));

    def = this->add("ironing_spacing", coFloat);
    def->label = L("Ironing line spacing");
    def->category = L("Quality");
    def->tooltip = L("This is the distance between the lines used for ironing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def           = this->add("ironing_inset", coFloat);
    def->label    = L("Ironing inset");
    def->category = L("Quality");
    def->tooltip  = L("The distance to keep from the edges. A value of 0 sets this to half of the nozzle diameter.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->max      = 100;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("ironing_speed", coFloat);
    def->label = L("Ironing speed");
    def->category = L("Quality");
    def->tooltip = L("This is the print speed for ironing lines.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(20));

    def           = this->add("ironing_angle", coFloat);
    def->label    = L("Ironing angle offset");
    def->category = L("Quality");
    def->tooltip  = L("The angle of ironing lines offset from the top surface.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 0;
    def->max      = 359;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def           = this->add("ironing_angle_fixed", coBool);
    def->label    = L("Fixed ironing angle");
    def->category = L("Quality");
    def->tooltip  = L("Use a fixed absolute angle for ironing.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("ironing_expansion", coFloat);
    def->label    = L("Ironing expansion");
    def->category = L("Quality");
    def->tooltip  = L("Expand or contract the ironing area.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = -100;
    def->max      = 100;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("zaa_enabled", coBool);
    def->label    = L("Z contouring enabled");
    def->category = L("Quality");
    def->tooltip  = L("Enable Z-layer contouring (aka Z-layer anti-aliasing).");
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("zaa_minimize_perimeter_height", coFloat);
    def->label    = L("Minimize wall height angle");
    def->category = L("Quality");
    def->tooltip  = L("Reduce the height of top-surface perimeters to match the model edge height.\n"
                      "Affects perimeters with a slope greater than this angle (degrees).\n"
                      "A reasonable value is 35. Set to 0 to disable.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min      = 0;
    def->max      = 90;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(35));

    def = this->add("zaa_dont_alternate_fill_direction", coBool);
    def->label    = L("Don't alternate fill direction");
    def->category = L("Quality");
    def->tooltip  = L("Disable alternating fill direction when using Z contouring.");
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("zaa_min_z", coFloat);
    def->label    = L("Minimum Z height");
    def->category = L("Quality");
    def->tooltip  = L("Minimum Z-layer height.\n"
                      "Also controls the slicing plane.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 0;
    def->max      = 100;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.05));

    def = this->add("layer_change_gcode", coString);
    def->label = L("Layer change G-code");
    def->tooltip = L("This G-code is inserted at every layer change after the Z lift.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("time_lapse_gcode",coString);
    def->label = L("Timelapse G-code");
    def->multiline = true;
    def->full_width = true;
    def->height =5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def             = this->add("wrapping_detection_gcode", coString);
    def->label      = L("Clumping detection G-code");
    def->multiline  = true;
    def->full_width = true;
    def->height     = 5;
    def->mode       = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("emit_machine_limits_to_gcode", coBool);
    def->label = L("Emit limits to G-code");
    def->category = L("Machine limits");
    def->tooltip = L("If enabled, the machine limits will be emitted to G-code file.\nThis option will be ignored if the G-code flavor is "
        "set to Klipper.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("machine_pause_gcode", coString);
    def->label = L("Pause G-code");
    def->tooltip = L("This G-code will be used as a code for the pause print. Users can insert pause G-code in the G-code viewer.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("template_custom_gcode", coString);
    def->label = L("Custom G-code");
    def->tooltip = L("This G-code will be used as a custom code.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("small_area_infill_flow_compensation", coBool);
    def->label = L("Small area flow compensation (beta)");
    def->category = L("Quality");
    def->tooltip = L("Enable flow compensation for small infill areas.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("small_area_infill_flow_compensation_model", coStrings);
    def->gui_type = ConfigOptionDef::GUIType::curve;
    def->label = L("Flow Compensation Model");
    def->tooltip = L(
        "Flow Compensation Model, used to adjust the flow for small infill "
        "areas. The model is a curve through points, each a pair of an "
        "extrusion length in mm and a flow correction factor. An extrusion "
        "gets the factor the curve gives for its length. The points are "
        "edited on a graph or in a table in the editor that the button opens.");
    def->mode = comAdvanced;
    def->gui_flags = "serialized";
    // Edited in a dialog, not in a text box. Still marked as multi-line text for
    // scripts/orca_profile_tool.py, which reads this mark from this file.
    def->multiline = true;
    def->set_default_value(new ConfigOptionStrings{"0,0", "\n0.2,0.4444", "\n0.4,0.6145", "\n0.6,0.7059", "\n0.8,0.7619", "\n1.5,0.8571", "\n2,0.8889", "\n3,0.9231", "\n5,0.9520", "\n10,1"});

    def = this->add("has_scarf_joint_seam", coBool);
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    {
        struct AxisDefault {
            std::string         name;
            std::vector<double> max_feedrate;
            std::vector<double> max_acceleration;
            std::vector<double> max_jerk;
        };
        std::vector<AxisDefault> axes {
            // name, max_feedrate,  max_acceleration, max_jerk
            { "x", { 500., 200. }, {  1000., 1000. }, { 10. , 10.  } },
            { "y", { 500., 200. }, {  1000., 1000. }, { 10. , 10.  } },
            { "z", {  12.,  12. }, {   500.,  200. }, {  0.2,  0.4 } },
            { "e", { 120., 120. }, {  5000., 5000. }, {  2.5,  2.5 } }
        };
        for (const AxisDefault &axis : axes) {
            std::string axis_upper = boost::to_upper_copy<std::string>(axis.name);
            // Add the machine feedrate limits for XYZE axes. (M203)
            def = this->add("machine_max_speed_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum speed %1%") % axis_upper).str();
            (void)L("Maximum speed X");
            (void)L("Maximum speed Y");
            (void)L("Maximum speed Z");
            (void)L("Maximum speed E");
            def->category = L("Machine limits");
            def->readonly = false;
            def->tooltip  = (boost::format("Maximum speed of the %1% axis") % axis_upper).str();
            (void)L("Maximum speed of the X axis");
            (void)L("Maximum speed of the Y axis");
            (void)L("Maximum speed of the Z axis");
            (void)L("Maximum speed of the E axis");
            def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
            def->min = 0;
            def->mode = comSimple;
            def->set_default_value(new ConfigOptionFloats(axis.max_feedrate));
            // Add the machine acceleration limits for XYZE axes (M201)
            def = this->add("machine_max_acceleration_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum acceleration %1%") % axis_upper).str();
            (void)L("Maximum acceleration X");
            (void)L("Maximum acceleration Y");
            (void)L("Maximum acceleration Z");
            (void)L("Maximum acceleration E");
            def->category = L("Machine limits");
            def->readonly = false;
            def->tooltip  = (boost::format("Maximum acceleration of the %1% axis") % axis_upper).str();
            (void)L("Maximum acceleration of the X axis");
            (void)L("Maximum acceleration of the Y axis");
            (void)L("Maximum acceleration of the Z axis");
            (void)L("Maximum acceleration of the E axis");
            def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
            def->min = 0;
            def->mode = comSimple;
            def->set_default_value(new ConfigOptionFloats(axis.max_acceleration));
            // Add the machine jerk limits for XYZE axes (M205)
            def = this->add("machine_max_jerk_" + axis.name, coFloats);
            def->full_label = (boost::format("Maximum jerk %1%") % axis_upper).str();
            (void)L("Maximum jerk X");
            (void)L("Maximum jerk Y");
            (void)L("Maximum jerk Z");
            (void)L("Maximum jerk E");
            def->category = L("Machine limits");
            def->readonly = false;
            def->tooltip  = (boost::format("Maximum jerk of the %1% axis") % axis_upper).str();
            (void)L("Maximum jerk of the X axis");
            (void)L("Maximum jerk of the Y axis");
            (void)L("Maximum jerk of the Z axis");
            (void)L("Maximum jerk of the E axis");
            def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
            def->min = 0;
            def->mode = comSimple;
            def->set_default_value(new ConfigOptionFloats(axis.max_jerk));
        }
    }
    // M205 J... [mm] machine junction deviation limits
    def = this->add("machine_max_junction_deviation", coFloats);
    def->full_label = L("Maximum Junction Deviation");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum junction deviation (M205 J, only apply if JD > 0 for Marlin Firmware\nIf your Marlin 2 printer uses Classic Jerk set this value to 0.)");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0.f;
    def->max = 0.3f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{ 0.01f });

    // M205 S... [mm/sec]
    def = this->add("machine_min_extruding_rate", coFloats);
    def->full_label = L("Minimum speed for extruding");
    def->category = L("Machine limits");
    def->tooltip = L("Minimum speed for extruding (M205 S)");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats{ 0., 0. });

    // M205 T... [mm/sec]
    def = this->add("machine_min_travel_rate", coFloats);
    def->full_label = L("Minimum travel speed");
    def->category = L("Machine limits");
    def->tooltip = L("Minimum travel speed (M205 T)");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats{ 0., 0. });

    // Bedslinger mass/force limits.
    // Consumed by GCode::mass_load_limited_machine_acceleration (curr_y_acceleration_limit)
    // and the printed-mass check. Default 0 keeps them inactive for existing printers.
    def = this->add("machine_max_force_Y", coFloat);
    def->full_label = L("Maximum force of the Y axis");
    def->category   = L("Machine limits");
    def->readonly   = false;
    def->tooltip    = L("The allowed maximum output force of Y axis");
    def->sidetext   = L_CONTEXT("N", "Newton");	// Newtons, CIS languages need translation
    def->min        = 0;
    def->mode       = comDevelop;
    def->set_default_value(new ConfigOptionFloat(0));

    def             = this->add("machine_bed_mass_Y", coFloat);
    def->full_label = L("Bed mass of the Y axis");
    def->category   = L("Machine limits");
    def->readonly   = false;
    def->tooltip    = L("The machine bed mass load of Y axis");
    def->sidetext   = L_CONTEXT("g", "gram");	// grams, CIS languages need translation
    def->min        = 0;
    def->mode       = comDevelop;
    def->set_default_value(new ConfigOptionFloat(0));

    def             = this->add("machine_max_printed_mass", coFloat);
    def->full_label = L("The allowed max printed mass");
    def->category   = L("Machine limits");
    def->readonly   = false;
    def->tooltip    = L("The allowed max printed mass on a plate");
    def->sidetext   = L_CONTEXT("g", "gram");	// grams, CIS languages need translation
    def->min        = 0;
    def->mode       = comDevelop;
    def->set_default_value(new ConfigOptionFloat(0));

    // M204 P... [mm/sec^2]
    def = this->add("machine_max_acceleration_extruding", coFloats);
    def->full_label = L("Maximum acceleration for extruding");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration for extruding (M204 P)");
    //                 "Marlin (legacy) firmware flavor will use this also "
    //                 "as travel acceleration (M204 T).");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->readonly = false;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats{ 1500., 1250. });


    // M204 R... [mm/sec^2]
    def = this->add("machine_max_acceleration_retracting", coFloats);
    def->full_label = L("Maximum acceleration for retracting");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration for retracting (M204 R)");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->readonly = false;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats{ 1500., 1250. });

    // M204 T... [mm/sec^2]
    def = this->add("machine_max_acceleration_travel", coFloats);
    def->full_label = L("Maximum acceleration for travel");
    def->category = L("Machine limits");
    def->tooltip = L("Maximum acceleration for travel (M204 T), it only applies to Marlin 2.");
    def->sidetext = L(u8"mm/s²");	// millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->readonly = false;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{ 0., 0. });

    // resonance avoidance ported over from qidi slicer
    def          = this->add("resonance_avoidance", coBool);
    def->label   = L("Resonance avoidance");
    def->tooltip = L("By reducing the speed of the outer wall to avoid the resonance zone of the printer, ringing on the surface of the "
                     "model are avoided.\n"
                     "Please turn this option off when testing ringing.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("min_resonance_avoidance_speed", coFloat);
    def->label    = L("Min");
    def->tooltip  = L("Minimum speed of resonance avoidance.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(70));

    def           = this->add("max_resonance_avoidance_speed", coFloat);
    def->label    = L("Max");
    def->tooltip  = L("Maximum speed of resonance avoidance.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(120));

    // Orca: Input Shaping support
    def          = this->add("input_shaping_emit", coBool);
    def->label   = L("Emit input shaping");
    def->tooltip = L("Override firmware input shaping settings.\nIf disabled, firmware settings are used.");
    def->mode    = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def               = this->add("input_shaping_type", coEnum);
    def->label        = L("Input shaper type");
    def->tooltip      = L("Choose the input shaper algorithm.\nDefault uses the firmware default settings.\nDisable turns off input shaping in the firmware.");
    def->enum_keys_map = &ConfigOptionEnum<InputShaperType>::get_enum_values();
    def->enum_values  = {"Default", "MZV", "ZV", "ZVD", "ZVDD", "ZVDDD", "EI", "EI2", "2HUMP_EI", "EI3", "3HUMP_EI", "DAA", "Disable"};
    def->enum_labels  = {L("Default"), L("MZV"), L("ZV"), L("ZVD"), L("ZVDD"), L("ZVDDD"), L("EI"), L("EI2"), L("2HUMP_EI"), L("EI3"), L("3HUMP_EI"), L("DAA"), L("Disable")};
    def->mode         = comExpert;
    def->set_default_value(new ConfigOptionEnum<InputShaperType>(InputShaperType::Default));

    def           = this->add("input_shaping_freq_x", coFloat);
    def->label    = L_CONTEXT("X", "Axis");
    def->tooltip  = L("Resonant frequency for the X axis input shaper.\nZero will use the firmware frequency.\nTo disable input shaping, use the Disable type.\nRRF: X and Y values are equal.");
    def->sidetext = L("Hz");	// Hertz, CIS languages need translation
    def->min      = 0;
    def->max      = 1000;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def           = this->add("input_shaping_freq_y", coFloat);
    def->label    = L_CONTEXT("Y", "Axis");
    def->tooltip  = L("Resonant frequency for the Y axis input shaper.\nZero will use the firmware frequency.\nTo disable input shaping, use the Disable type.");
    def->sidetext = L("Hz");	// Hertz, CIS languages need translation
    def->min      = 0;
    def->max      = 1000;
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionFloat(0));

    def          = this->add("input_shaping_damp_x", coFloat);
    def->label   = L_CONTEXT("X", "Axis");
    def->tooltip = L("Damping ratio for the X axis input shaper.\nZero will use the firmware damping ratio.\nTo disable input shaping, use the Disable type.\nRRF: X and Y values are equal.");
    def->min     = 0;
    def->max     = 1;
    def->mode    = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def          = this->add("input_shaping_damp_y", coFloat);
    def->label   = L_CONTEXT("Y", "Axis");
    def->tooltip = L("Damping ratio for the Y axis input shaper.\nZero will use the firmware damping ratio.\nTo disable input shaping, use the Disable type.");
    def->min     = 0;
    def->max     = 1;
    def->mode    = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("fan_max_speed", coFloats);
    def->label = L("Fan speed");
    def->tooltip = L("The part cooling fan speed may be increased when auto cooling is enabled. This is the maximum speed for the part cooling fan.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats { 100 });

    def = this->add("max_layer_height", coFloats);
    def->label = L("Max");
    def->tooltip = L("The highest printable layer height for the extruder. "
                     "Used to limit the maximum layer height when enable adaptive layer height.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("max_volumetric_extrusion_rate_slope", coFloat);
    def->label = L("Extrusion rate smoothing");
    def->tooltip = L("This parameter smooths out sudden extrusion rate changes that happen when " 
                     "the printer transitions from printing a high flow (high speed/larger width) "
                     "extrusion to a lower flow (lower speed/smaller width) extrusion and vice versa.\n\n"
                     "It defines the maximum rate by which the extruded volumetric flow in mm³/s can change over time. "
                     "Higher values mean higher extrusion rate changes are allowed, resulting in faster speed transitions.\n\n" 
                     "A value of 0 disables the feature.\n\n"
                     "For a high speed, high flow direct drive printer (like the Bambu lab or Voron) this value is usually not needed. "
                     "However it can provide some marginal benefit in certain cases where feature speeds vary greatly. For example, "
                     "when there are aggressive slowdowns due to overhangs. In these cases a high value of around 300-350 mm³/s² is "
                     "recommended as this allows for just enough smoothing to assist pressure advance achieve a smoother flow transition.\n\n"
                     "For slower printers without pressure advance, the value should be set much lower. "
                     "A value of 10-15 mm³/s² is a good starting point for direct drive extruders and 5-10 mm³/s² for Bowden style.\n\n"
                     "This feature is known as Pressure Equalizer in Prusa slicer.\n\n"
                     "Note: this parameter disables arc fitting.");
    def->sidetext = L(u8"mm³/s²");	// cubic millimeters per second per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("max_volumetric_extrusion_rate_slope_segment_length", coFloat);
    def->label = L("Smoothing segment length");
    def->tooltip = L("A lower value results in smoother extrusion rate transitions. "
                     "However, this results in a significantly larger G-code file and more instructions for the printer to process.\n\n"
                     "A value of 3 works well for most cases. If your printer is stuttering, increase this value to reduce the number of adjustments made.");
    def->min = 0.5;
    def->max = 5;
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(3.0));
    
    def = this->add("extrusion_rate_smoothing_external_perimeter_only", coBool);
    def->label = L("Apply only on external features");
    def->tooltip = L("Applies extrusion rate smoothing only on external perimeters and overhangs. This can help reduce artefacts due to sharp speed transitions on externally visible "
                     "overhangs without impacting the print speed of features that will not be visible to the user.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));


    def = this->add("fan_min_speed", coFloats);
    def->label = L("Fan speed");
    def->tooltip = L("Minimum speed for part cooling fan.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats { 20 });

    def = this->add("additional_cooling_fan_speed", coInts);
    def->label = L("Fan speed");
    def->tooltip = L("Speed of auxiliary part cooling fan. Auxiliary fan will run at this speed during printing except the first several layers "
                     "which is defined by no cooling layers.\nPlease enable auxiliary_fan in printer settings to use this feature.\nG-code command: M106 P2 S(0-255)");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts { 0 });

    def = this->add("close_additional_fan_first_x_layers", coInts);
    def->label = L("For the first");
    def->tooltip = L("Set special auxiliary cooling fan for the first certain layers.");
    def->sidetext = L("layers");
    def->min = 0;
    def->max = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts { 1 });

    def = this->add("additional_fan_full_speed_layer", coInts);
    def->label = L("Full fan speed at layer");
    def->tooltip = L("Auxiliary fan speed will be ramped up linearly from layer \"For the first\" to maximum at layer \"Full fan speed at layer\".\n"
                     "\"Full fan speed at layer\" will be ignored if lower than \"For the first\", in which case the fan will run at maximum allowed speed at layer \"For the first\" + 1.");
    def->min = 0;
    def->max = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInts { 0 });

    def = this->add("first_x_layer_fan_speed", coFloats);
    def->label = L("Fan speed");
    def->tooltip = L("Special auxiliary cooling fan speed, effective only for the first x layers.");
    def->sidetext = "%";
    def->min = 0;
    def->max = 100;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats { 0 });

    def = this->add("min_layer_height", coFloats);
    def->label = L("Min");
    def->tooltip = L("The lowest printable layer height for the extruder. "
                     "Used to limit the minimum layer height when enable adaptive layer height.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0.07 });

    def = this->add("slow_down_min_speed", coFloats);
    def->label = L("Min print speed");
    def->tooltip = L("The minimum print speed to which the printer slows down to maintain the minimum layer time defined above "
                     "when the slowdown for better layer cooling is enabled.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 10. });

    def = this->add("nozzle_diameter", coFloats);
    def->label = L("Nozzle diameter");
    def->tooltip = L("The diameter of nozzle.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->max = 100;
    def->set_default_value(new ConfigOptionFloats { 0.4 });

    def = this->add("notes", coString);
    def->label = L("Configuration notes");
    def->tooltip = L("You can put here your personal notes. This text will be added to the G-code "
                   "header comments.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("host_type", coEnum);
    def->label = L("Host Type");
    def->tooltip = L("Orca Slicer can upload G-code files to a printer host. This field must contain "
                   "the kind of the host.");
    def->enum_keys_map = &ConfigOptionEnum<PrintHostType>::get_enum_values();
    def->enum_values.push_back("prusalink");
    def->enum_values.push_back("prusaconnect");
    def->enum_values.push_back("octoprint");
    def->enum_values.push_back("duet");
    def->enum_values.push_back("ultimaker");
    def->enum_values.push_back("flashair");
    def->enum_values.push_back("astrobox");
    def->enum_values.push_back("repetier");
    def->enum_values.push_back("mks");
    def->enum_values.push_back("esp3d");
    def->enum_values.push_back("crealityprint");
    def->enum_values.push_back("obico");
    def->enum_values.push_back("flashforge");
    def->enum_values.push_back("simplyprint");
    def->enum_values.push_back("elegoolink");
    def->enum_values.push_back("3dprinteros");
    def->enum_values.push_back("moonraker");
    def->enum_labels.push_back("PrusaLink");
    def->enum_labels.push_back("PrusaConnect");
    def->enum_labels.push_back("Octo/Klipper");
    def->enum_labels.push_back("Duet");
    def->enum_labels.push_back("UltiMaker");
    def->enum_labels.push_back("FlashAir");
    def->enum_labels.push_back("AstroBox");
    def->enum_labels.push_back("Repetier");
    def->enum_labels.push_back("MKS");
    def->enum_labels.push_back("ESP3D");
    def->enum_labels.push_back("CrealityPrint");
    def->enum_labels.push_back("Obico");
    def->enum_labels.push_back("Flashforge");
    def->enum_labels.push_back("SimplyPrint");
    def->enum_labels.push_back("Elegoo Link");
    def->enum_labels.push_back("3DPrinterOS");
    def->enum_labels.push_back("Moonraker (Klipper)");
    def->mode = comAdvanced;
    def->cli = ConfigOptionDef::nocli;
    def->set_default_value(new ConfigOptionEnum<PrintHostType>(htOctoPrint));

    def = this->add("nozzle_volume", coFloats);
    def->label = L("Nozzle volume");
    def->tooltip = L("Volume of nozzle between the filament cutter and the end of the nozzle");
    def->sidetext = L(u8"mm³");	// cubic millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->readonly = false;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable { 0.0 });

    def = this->add("cooling_tube_retraction", coFloat);
    def->label = L("Cooling tube position");
    def->tooltip = L("Distance of the center-point of the cooling tube from the extruder tip.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(91.5));

    def = this->add("cooling_tube_length", coFloat);
    def->label = L("Cooling tube length");
    def->tooltip = L("Length of the cooling tube to limit space for cooling moves inside it.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.));

    def = this->add("high_current_on_filament_swap", coBool);
    def->label = L("High extruder current on filament swap");
    def->tooltip = L("It may be beneficial to increase the extruder motor current during the filament exchange"
                   " sequence to allow for rapid ramming feed rates and to overcome resistance when loading"
                   " a filament with an ugly shaped tip.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(0));

    def = this->add("parking_pos_retraction", coFloat);
    def->label = L("Filament parking position");
    def->tooltip = L("Distance of the extruder tip from the position where the filament is parked "
                      "when unloaded. This should match the value in printer firmware.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(92.));

    def = this->add("extra_loading_move", coFloat);
    def->label = L("Extra loading distance");
    def->tooltip = L("When set to zero, the distance the filament is moved from parking position during load "
                      "is exactly the same as it was moved back during unload. When positive, it is loaded further, "
                      "if negative, the loading move is shorter than unloading.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-2.));

    def = this->add("start_end_points", coPoints);
    def->label = L("Start end points");
    def->tooltip  = L("The start and end points which are from the cutter area to the excess chute.");
    def->mode     = comDevelop;
    def->readonly = true;
    // start and end point is from the change_filament_gcode
    def->set_default_value(new ConfigOptionPoints{Vec2d(30, -3), Vec2d(54, 245)});

    def = this->add("reduce_infill_retraction", coBool);
    def->label = L("Reduce infill retraction");
    def->tooltip = L("Don\'t retract when the travel is entirely within an infill area. That means the oozing can\'t been seen. This can reduce times of retraction for complex model and save printing time, but make slicing and G-code generating slower.\n\nNote that Z-hop is also not performed in areas where retraction is skipped.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("ooze_prevention", coBool);
    def->label = L("Enable");
    def->tooltip = L("This option will drop the temperature of the inactive extruders to prevent oozing.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("filename_format", coString);
    def->label = L("Filename format");
    def->tooltip = L("Users can decide project file names when exporting.");
    def->full_width = true;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("{input_filename_base}_{filament_type[initial_tool]}_{print_time}.gcode"));

    def = this->add("make_overhang_printable", coBool);
    def->label = L("Make overhangs printable");
    def->category = L("Quality");
    def->tooltip = L("Modify the geometry to print overhangs without support material.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("make_overhang_printable_angle", coFloat);
    def->label = L("Make overhangs printable - Maximum angle");
    def->category = L("Quality");
    def->tooltip = L("Maximum angle of overhangs to allow after making more steep overhangs printable."
                     "90° will not change the model at all and allow any overhang, while 0 will "
                     "replace all overhangs with conical material.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode = comAdvanced;
    def->min = 0.;
    def->max = 90.;
    def->set_default_value(new ConfigOptionFloat(55.));

    def = this->add("make_overhang_printable_hole_size", coFloat);
    def->label = L("Make overhangs printable - Hole area");
    def->category = L("Quality");
    def->tooltip = L("Maximum area of a hole in the base of the model before it's filled by conical material. "
                     "A value of 0 will fill all the holes in the model base.");
    def->sidetext = L(u8"mm²");	// square millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->min = 0.;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("detect_overhang_wall", coBool);
    def->label = L("Detect overhang walls");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("This detects the overhang percentage relative to line width and uses a different speed to print. For 100% overhang, bridging speed is used.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("unsupported_wall_last", coBool);
    def->label = L("Print unsupported walls last");
    def->category = L("Quality");
    def->tooltip = L("Wall loops that lie entirely in mid air are printed once something can hold them:\n"
                     "they are extruded after the other walls of their island, innermost first, whatever the wall order is.\n"
                     "A loop that only the bridges of this layer can anchor waits until those bridges are printed, while a loop running "
                     "alongside a supported wall keeps its place before the infill, which needs it as an anchor.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("outer_wall_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Outer walls");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print outer walls.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("inner_wall_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Inner walls");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print inner walls.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("inner_wall_line_width", coFloatOrPercent);
    def->label = L("Inner wall");
    def->category = L("Quality");
    def->tooltip = L("Line width of inner wall. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("inner_wall_speed", coFloats);
    def->label = L("Inner wall");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for inner walls.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->aliases = { "perimeter_feed_rate" };
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{60});

    def = this->add("wall_loops", coInt);
    def->label = L("Wall loops");
    def->category = L("Strength");
    def->tooltip = L("This is the number of walls per layer.");
    def->min = 0;
    def->max = 1000;
    def->set_default_value(new ConfigOptionInt(2));
    
    def = this->add("alternate_extra_wall", coBool);
    def->label = L("Alternate extra wall");
    def->category = L("Strength");
    def->tooltip = L("This setting adds an extra wall to every other layer. This way the infill gets wedged vertically between the walls, resulting in stronger prints.\n\n"
                     "When this option is enabled, the ensure vertical shell thickness option needs to be disabled.\n\n"
                     "Using lightning infill together with this option is not recommended as there is limited infill to anchor the extra perimeters to.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));
    
    def = this->add("post_process", coStrings);
    def->label = L("Post-processing Scripts");
    def->tooltip = L("If you want to process the output G-code through custom scripts, "
                   "just list their absolute paths here. Separate multiple scripts with a semicolon. "
                   "Scripts will be passed the absolute path to the G-code file as the first argument, "
                   "and they can access the Orca Slicer config settings by reading environment variables.");
    def->gui_flags = "serialized";
    def->multiline = true;
    def->full_width = true;
    def->height = 6;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("process_change_extrusion_role_gcode", coString);
    def->label = L("Change extrusion role G-code (process)");
    def->tooltip = L("This G-code is inserted when the extrusion role is changed. It runs after the machine and filament extrusion role G-code.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("plugins", coStrings);
    def->label = L("Plugins Used");
    def->tooltip = L("Plugin capabilities referenced by this preset, stored as name;uuid;capability.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("slicing_pipeline_plugin", coStrings);
    def->label = L("Slicing Pipeline Plugin");
    def->tooltip = L("Python plugins invoked at each slicing pipeline step to read and modify intermediate slicing data, "
                   "including a final G-code post-processing step. Research/experimental.");
    def->gui_type = ConfigOptionDef::GUIType::plugin_picker;
    def->plugin_type = "slicing-pipeline";
    def->full_width = true;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("printer_model", coString);
    def->label = L("Printer type");
    def->tooltip = L("Type of the printer.");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_notes", coString);
    def->label = L("Printer notes");
    def->tooltip = L("You can put your notes regarding the printer here.");
    def->multiline = true;
    def->full_width = true;
    def->height = 13;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());
    
    def = this->add("printer_variant", coString);
    def->label = L("Printer variant");
    //def->tooltip = L("Name of the printer variant. For example, the printer variants may be differentiated by a nozzle diameter.");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("process_nozzle_diameter_mode", coString);
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("print_settings_id", coString);
    def->set_default_value(new ConfigOptionString());
    //BBS: open this option to command line
    //def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_nozzle_diameter_mode", coString);
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_settings_id", coString);
    def->set_default_value(new ConfigOptionString());
    //BBS: open this option to command line
    //def->cli = ConfigOptionDef::nocli;

    def = this->add("raft_contact_distance", coFloat);
    def->label = L("Raft contact Z distance");
    def->category = L("Support");
    def->tooltip = L("Z gap between raft and object. If Support Top Z Distance is 0, this value is ignored and the object is printed in direct contact with the raft (no gap).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("raft_expansion", coFloat);
    def->label = L("Raft expansion");
    def->category = L("Support");
    def->tooltip = L("This expands all raft layers in XY plane.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.5));

    def = this->add("raft_first_layer_density", coPercent);
    def->label = L("First layer density");
    def->category = L("Support");
    def->tooltip = L("This is the density of the first raft or support layer.");
    def->sidetext = "%";
    def->min = 10;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(90));

    def = this->add("raft_first_layer_expansion", coFloat);
    def->label = L("First layer expansion");
    def->category = L("Support");
    def->tooltip = L("This expands the first raft or support layer to improve bed adhesion.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    //BBS: change from 3.0 to 2.0
    def->set_default_value(new ConfigOptionFloat(2.0));

    def = this->add("raft_layers", coInt);
    def->label = L("Raft layers");
    def->category = L("Support");
    def->tooltip = L("Object will be raised by this number of support layers. "
                     "Use this function to avoid warping when printing ABS.");
    def->sidetext = L("layers");
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(INITIAL_RAFT_LAYERS));

    def = this->add("resolution", coFloat);
    def->label = L("Resolution");
    def->tooltip = L("The G-code path is generated after simplifying the contour of models to avoid too many points and G-code lines. Smaller values mean higher resolution and more time required to slice.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.01));

    def = this->add("retraction_minimum_travel", coFloats);
    def->label = L("Travel distance threshold");
    def->tooltip = L("Only trigger retraction when the travel distance is longer than this threshold.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 2. });

    def = this->add("retract_before_wipe", coPercents);
    def->label = L("Retract amount before wipe");
    def->tooltip = L("This is the length of fast retraction before a wipe, relative to retraction length.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercents { 100 });

    // Orca:
    def = this->add("retract_after_wipe", coPercents);
    def->label = L("Retract amount after wipe");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("This is the length of fast retraction after wipe, relative to retraction length.\n"
                     "The value will be clamped by 100% minus the retract amount before the wipe value.");
    def->sidetext = "%";
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionPercents { 0 });

    def = this->add("retract_when_changing_layer", coBools);
    def->label = L("Retract on layer change");
    def->tooltip = L("This forces a retraction on layer changes.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools { false });

    def = this->add("retraction_length", coFloats);
    def->label = L("Length");
    def->full_label = L("Retraction Length");
    def->tooltip = L("Some amount of material in extruder is pulled back to avoid ooze during long travel. "
                     "Set zero to disable retraction.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats { 0.8 });

    def = this->add("enable_long_retraction_when_cut",coInt);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInt {0});

    def = this->add("long_retractions_when_cut", coBools);
    def->label = L("Long retraction when cut (beta)");
    def->tooltip = L("Experimental feature: Retracting and cutting off the filament at a longer distance during changes to minimize purge. "
                     "While this reduces flush significantly, it may also raise the risk of nozzle clogs or other printing problems.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBools {false});

    def = this->add("retraction_distances_when_cut",coFloats);
    def->label = L("Retraction distance when cut");
    def->tooltip = L("Experimental feature: Retraction length before cutting off during filament change.");
    def->mode = comDevelop;
    // ORCA: 0 is the "no long retraction" value GCode.cpp tests for.
    def->min = 0;
    def->max = 100;
    def->set_default_value(new ConfigOptionFloats {18});

    def = this->add("long_retractions_when_ec", coBools);
    def->label = L("Long retraction when extruder change");
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionBoolsNullable {false});

    def = this->add("retraction_distances_when_ec", coFloats);
    def->label = L("Retraction distance when extruder change");
    def->mode = comAdvanced;
    def->nullable = true;
    def->min = 0;
    def->max = 10;
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->set_default_value(new ConfigOptionFloatsNullable{10});

    def = this->add("retract_length_toolchange", coFloats);
    def->label = L("Retraction Length (Toolchange)");
    def->tooltip = L("When retraction is triggered before changing tool, filament is pulled back "
                  "by the specified amount (the length is measured on raw filament, before it enters "
                  "the extruder).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 10. });

    def = this->add("z_hop", coFloats);
    def->label = L("Z-hop height");
    def->tooltip = L("Whenever there is a retraction, the nozzle is lifted a little to create clearance between the nozzle and the print. This prevents the nozzle from hitting the print when traveling more. Using spiral lines to lift Z can prevent stringing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comSimple;
    def->min = 0;
    def->max = 5;
    def->set_default_value(new ConfigOptionFloats { 0.4 });

    def             = this->add("retract_lift_above", coFloats);
    def->label      = L("Z-hop lower boundary");
    def->tooltip    = L("Z-hop will only come into effect when Z is above this value and is below the parameter: \"Z-hop upper boundary\".");
    def->sidetext   = L("mm");	// millimeters, CIS languages need translation
    def->mode       = comAdvanced;
    def->min        = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def             = this->add("retract_lift_below", coFloats);
    def->label      = L("Z-hop upper boundary");
    def->tooltip    = L("If this value is positive, Z-hop will only come into effect when Z is above the parameter: \"Z-hop lower boundary\" and is below this value.");
    def->sidetext   = L("mm");	// millimeters, CIS languages need translation
    def->mode       = comAdvanced;
    def->min        = 0;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("z_hop_types", coEnums);
    def->label = L("Z-hop type");
    def->tooltip = L("Type of Z-hop.");
    def->enum_keys_map = &ConfigOptionEnum<ZHopType>::get_enum_values();
    def->enum_values.push_back("Auto Lift");
    def->enum_values.push_back("Normal Lift");
    def->enum_values.push_back("Slope Lift");
    def->enum_values.push_back("Spiral Lift");
    def->enum_labels.push_back(L("Auto"));
    def->enum_labels.push_back(L("Normal"));
    def->enum_labels.push_back(L("Slope"));
    def->enum_labels.push_back(L("Spiral"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnumsGeneric{ ZHopType::zhtSlope });

    def = this->add("travel_slope", coFloats);
    def->label = L("Traveling angle");
    def->tooltip = L("Traveling angle for Slope and Spiral Z-hop type. Setting it to 90° results in Normal Lift.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode = comAdvanced;
    def->min = 1;
    def->max = 90;
    def->set_default_value(new ConfigOptionFloats { 3 });

    def = this->add("retract_lift_above", coFloats);
    def->label = L("Only lift Z above");
    def->tooltip = L("If you set this to a positive value, Z lift will only take place above the specified absolute Z.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_lift_below", coFloats);
    def->label = L("Only lift Z below");
    def->tooltip = L("If you set this to a positive value, Z lift will only take place below the specified absolute Z.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{0.});

    def = this->add("retract_lift_enforce", coEnums);
    def->label = L("On surfaces");
    def->tooltip = L("Enforce Z-Hop behavior. This setting is impacted by the above settings (Only lift Z above/below).");
    def->enum_keys_map = &ConfigOptionEnum<RetractLiftEnforceType>::get_enum_values();
    def->enum_values.push_back("All Surfaces");
    def->enum_values.push_back("Top Only");
    def->enum_values.push_back("Bottom Only");
    def->enum_values.push_back("Top and Bottom");
    def->enum_labels.push_back(L("All Surfaces"));
    def->enum_labels.push_back(L("Top Only"));
    def->enum_labels.push_back(L("Bottom Only"));
    def->enum_labels.push_back(L("Top and Bottom"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnumsGeneric{RetractLiftEnforceType ::rletAllSurfaces});

    def = this->add("extruder_type", coEnums);
    // internal use only, don't need translation
    def->label = "Type";
    def->tooltip = "This setting is only used for initial value of manual calibration of pressure advance. Bowden extruder usually has larger PA value. This setting doesn't influence normal slicing.";
    def->enum_keys_map = &ConfigOptionEnum<ExtruderType>::get_enum_values();
    def->enum_values.push_back("Direct Drive");
    def->enum_values.push_back("Bowden");
    def->enum_labels.push_back(L("Direct Drive"));
    def->enum_labels.push_back(L("Bowden"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnumsGeneric{ ExtruderType::etDirectDrive });

    //BBS
    def = this->add("nozzle_volume_type", coEnums);
    // internal use only, don't need translation
    def->label = "Nozzle Volume Type";
    def->tooltip = "Nozzle volume type for extruders.";
    def->enum_keys_map = &ConfigOptionEnum<NozzleVolumeType>::get_enum_values();
    // Listed in display order. A position is not necessarily the enum value,
    // so map a position to its NozzleVolumeType through enum_keys_map.
    def->enum_values.push_back(L("Standard"));
    def->enum_values.push_back(L("High Flow"));
    def->enum_values.push_back(L("Hybrid"));
    def->enum_values.push_back(L("TPU High Flow"));
    def->enum_values.push_back(L("TPU285"));
    def->enum_values.push_back(L("E3D High Flow"));
    def->enum_values.push_back(L("Extra High Flow"));
    def->enum_labels.push_back(L("Standard"));
    def->enum_labels.push_back(L("High Flow"));
    def->enum_labels.push_back(L("Hybrid"));
    def->enum_labels.push_back(L("TPU High Flow"));
    def->enum_labels.push_back(L("TPU285"));
    def->enum_labels.push_back(L("E3D High Flow"));
    def->enum_labels.push_back(L("Extra High Flow"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnumsGeneric{ NozzleVolumeType::nvtStandard });

    def = this->add("default_nozzle_volume_type", coEnums);
    // internal use only, don't need translation
    def->label = "Default Nozzle Volume Type.";
    def->tooltip = "Default Nozzle volume type for extruders in this printer.";
    def->enum_keys_map = &ConfigOptionEnum<NozzleVolumeType>::get_enum_values();
    def->enum_values.push_back(L("Standard"));
    def->enum_values.push_back(L("High Flow"));
    def->enum_values.push_back(L("Hybrid"));
    def->enum_values.push_back(L("TPU High Flow"));
    def->enum_values.push_back(L("TPU285"));
    def->enum_values.push_back(L("E3D High Flow"));
    def->enum_values.push_back(L("Extra High Flow"));
    def->enum_labels.push_back(L("Standard"));
    def->enum_labels.push_back(L("High Flow"));
    def->enum_labels.push_back(L("Hybrid"));
    def->enum_labels.push_back(L("TPU High Flow"));
    def->enum_labels.push_back(L("TPU285"));
    def->enum_labels.push_back(L("E3D High Flow"));
    def->enum_labels.push_back(L("Extra High Flow"));
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnumsGeneric{ NozzleVolumeType::nvtStandard });

    def = this->add("extruder_variant_list", coStrings);
    // internal use only, don't need translation
    def->label = "Extruder variant list";
    def->tooltip = "Extruder variant list.";
    def->set_default_value(new ConfigOptionStrings { "Direct Drive Standard" });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("extruder_ams_count", coStrings);
    // internal use only, don't need translation
    def->label = "Extruder AMS count";
    def->tooltip = "AMS counts per extruder.";
    def->set_default_value(new ConfigOptionStrings { });

    // Multi-nozzle: per-extruder physical nozzle inventory by volume type,
    // "<volume_type>#<count>" tokens joined by "|". Internal use only, no translation.
    def = this->add("default_extruder_nozzle_stats", coStrings);
    def->set_default_value(new ConfigOptionStrings{});

    def = this->add("extruder_nozzle_stats", coStrings);
    def->label = "Extruder nozzle stats";
    def->tooltip = "Physical nozzle counts per extruder, keyed by nozzle volume type.";
    def->set_default_value(new ConfigOptionStrings { });

    // Multi nozzle diameter mode (H3C rack with mixed nozzle sizes). Ported from BambuStudio.
    def = this->add("filament_diameter_map", coStrings);
    def->label = "Filament selected nozzle diameters";
    def->tooltip = "Per-filament explicitly selected nozzle diameter. Empty means not selected.";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionStrings {});

    def = this->add("multi_nozzle_diameter_mode", coBool);
    def->label = "Multi nozzle diameter mode";
    def->tooltip = "Let one plate print with several nozzle diameters. When disabled, the machine is treated "
                   "as offering a single nozzle diameter and slicing keeps the single-diameter behavior.";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool { false });

    // Bambu Studio stamps this on the printer presets it saves (made in single or multi diameter mode), so its
    // printer presets and 3MF projects carry it. Registered only so those load without an unrecognized key: nothing
    // in Orca reads or writes it, and it is not in the printer option list in Preset.cpp.
    def = this->add("printer_nozzle_diameter_mode", coString);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionString(""));
    def->cli = ConfigOptionDef::nocli;

    def = this->add("extruder_nozzle_diameter", coFloats);
    def->label = "Extruder nozzle diameter";
    def->tooltip = "Per-slot nozzle diameter, flat list in physical nozzle order. Lets one extruder mix "
                   "nozzles of different diameters; falls back to nozzle_diameter when not provided.";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats {});

    def = this->add("extruder_nozzle_slot", coInts);
    def->label = "Extruder nozzle slot";
    def->tooltip = "Physical slot index for each installed nozzle (flat list, same order as "
                   "extruder_nozzle_volume_type). Makes the nozzle id equal the physical slot even when some "
                   "slots are empty; falls back to dense ordering when not provided.";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts {});

    // Hotend rack (H3C): how many nozzles each extruder has installed. With extruder_nozzle_volume_type,
    // extruder_nozzle_diameter and extruder_nozzle_slot it makes up the per-slot rack model described in
    // PrintConfig.hpp; configured_nozzle_diameters() reads it to find the installed nozzle sizes.
    // Default {1}, one nozzle per extruder, so printers without a rack are unaffected.
    // Internal use only, no translation.
    def = this->add("extruder_nozzle_count", coInts);
    def->label = "extruder nozzle count";
    def->tooltip = "extruder nozzle count";
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{1});

    // Hotend rack (H3C): the volume type of each installed nozzle, one entry per nozzle with the extruders
    // back to back, in the counts extruder_nozzle_count gives. Part of the per-slot rack model described in
    // PrintConfig.hpp. Registers the physical types only (no Hybrid). Internal use only, no translation.
    def = this->add("extruder_nozzle_volume_type", coEnums);
    def->label = "Extruder nozzle volume type";
    def->tooltip = "Nozzle volume type per physical nozzle of an extruder.";
    def->enum_keys_map = &ConfigOptionEnum<NozzleVolumeType>::get_enum_values();
    def->enum_values.push_back("Standard");
    def->enum_values.push_back("High Flow");
    def->enum_values.push_back("TPU High Flow");
    def->enum_values.push_back("TPU285");
    def->enum_values.push_back("E3D High Flow");
    def->enum_values.push_back("Extra High Flow");
    def->enum_labels.push_back("Standard");
    def->enum_labels.push_back("High Flow");
    def->enum_labels.push_back("TPU High Flow");
    def->enum_labels.push_back("TPU285");
    def->enum_labels.push_back("E3D High Flow");
    def->enum_labels.push_back("Extra High Flow");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnumsGeneric{ NozzleVolumeType::nvtStandard });

    // Rack inventory project data; installed entries retain their physical slot and health.
    def = this->add("extruder_nozzle_diameter", coFloats);
    def->set_default_value(new ConfigOptionFloats{});
    def = this->add("extruder_nozzle_slot", coInts);
    def->set_default_value(new ConfigOptionInts{});
    def = this->add("extruder_nozzle_status", coInts);
    def->set_default_value(new ConfigOptionInts{});

    def = this->add("enable_filament_dynamic_map", coBool);
    def->label = L("Enable filament dynamic map");
    def->tooltip = L("Enable dynamic filament mapping during print.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("has_filament_switcher", coBool);
    def->label = L("Has filament switcher");
    def->tooltip = L("Printer has a filament switcher hardware (e.g., AMS).");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("printer_extruder_id", coInts);
    // internal use only, don't need translation
    def->label = "Printer extruder id";
    def->tooltip = "Printer extruder id.";
    def->set_default_value(new ConfigOptionInts { 1 });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("printer_extruder_variant", coStrings);
    // internal use only, don't need translation
    def->label = "Printer's extruder variant";
    def->tooltip = "Printer's extruder variant.";
    def->set_default_value(new ConfigOptionStrings { "Direct Drive Standard" });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("master_extruder_id", coInt);
    // internal use only, don't need translation
    def->label = "Master extruder id";
    def->tooltip = "Default extruder id to place filament.";
    def->set_default_value(new ConfigOptionInt{ 1 });

    def = this->add("print_extruder_id", coInts);
    // internal use only, don't need translation
    def->label = "Print extruder id";
    def->tooltip = "Print extruder id.";
    def->set_default_value(new ConfigOptionInts { 1 });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("print_extruder_variant", coStrings);
    // internal use only, don't need translation
    def->label = "Print's extruder variant";
    def->tooltip = "Print's extruder variant.";
    def->set_default_value(new ConfigOptionStrings { "Direct Drive Standard" });
    def->cli = ConfigOptionDef::nocli;

    /*def = this->add("filament_extruder_id", coInts);
    def->label = "Filament extruder id";
    def->tooltip = "Filament extruder id.";
    def->set_default_value(new ConfigOptionInts { 1 });
    def->cli = ConfigOptionDef::nocli;*/

    def = this->add("filament_extruder_variant", coStrings);
    // internal use only, don't need translation
    def->label = "Filament's extruder variant";
    def->tooltip = "Filament's extruder variant.";
    def->set_default_value(new ConfigOptionStrings { "Direct Drive Standard" });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("filament_self_index", coInts);
    // internal use only, don't need translation
    def->label = "Filament self index";
    def->tooltip = "Filament self index.";
    def->set_default_value(new ConfigOptionInts { 1 });
    def->cli = ConfigOptionDef::nocli;

    def = this->add("retract_restart_extra", coFloats);
    def->label = L("Extra length on restart");
    def->tooltip = L("When the retraction is compensated after the travel move, the extruder will push "
                  "this additional amount of filament. This setting is rarely needed.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("retract_restart_extra_toolchange", coFloats);
    def->label = L("Extra length on restart (Toolchange)");
    def->tooltip = L("When the retraction is compensated after changing tool, the extruder will push "
                  "this additional amount of filament.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    def = this->add("retraction_speed", coFloats);
    def->label = L("Retraction speed");
    def->full_label = L("Retraction speed");
    def->tooltip = L("Speed for retracting filament from the nozzle.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 30. });

    def = this->add("deretraction_speed", coFloats);
    def->label = L("Deretraction speed");
    def->full_label = L("Deretraction speed");
    def->tooltip = L("Speed for reloading filament into the nozzle. Zero means same speed of retraction.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 0. });

    // Per-(extruder,variant) deretraction speed at an extruder change. This value
    // ships in multi-extruder machine profiles but has no slicer consumer — it is a device/firmware-facing
    // profile key. Registered here (ConfigDef-only, no FullPrintConfig static member) so X2D/P2S profiles
    // that already carry it — and the H2D/A2L leaves — validate as a known key; unread by the slicer.
    // nullable so absent leaves stay nil (excluded from the g-code config block).
    def = this->add("deretract_speed_extruder_change", coFloats);
    def->label = L("Deretraction speed (extruder change)");
    def->tooltip = L("Speed for reloading filament into the nozzle when switching extruder.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable { 0. });

    def = this->add("use_firmware_retraction", coBool);
    def->label = L("Use firmware retraction");
    def->tooltip = L("This experimental setting uses G10 and G11 commands to have the firmware "
                   "handle the retraction. This is only supported in recent Marlin.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("bbl_calib_mark_logo", coBool);
    def->label = L("Show auto-calibration marks");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("disable_m73", coBool);
    def->label = L("Disable set remaining print time");
    def->tooltip = L("Disable generating of the M73: Set remaining print time in the final G-code.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("seam_position", coEnum);
    def->label = L("Seam position");
    def->category = L("Quality");
    def->tooltip = L("This is the starting position for each part of the outer wall.");
    def->enum_keys_map = &ConfigOptionEnum<SeamPosition>::get_enum_values();
    def->enum_values.push_back("nearest");
    def->enum_values.push_back("aligned");
    def->enum_values.push_back("aligned_back");
    def->enum_values.push_back("back");
    def->enum_values.push_back("random");
    def->enum_labels.push_back(L("Nearest"));
    def->enum_labels.push_back(L("Aligned"));
    def->enum_labels.push_back(L("Aligned back"));
    def->enum_labels.push_back(L("Back"));
    def->enum_labels.push_back(L("Random"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<SeamPosition>(spAligned));

    def = this->add("staggered_inner_seams", coBool);
    def->label = L("Staggered inner seams");
    def->category = L("Quality");
    def->tooltip = L("This option causes the inner seams to be shifted backwards based on their depth, forming a zigzag pattern.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));
    
    def = this->add("seam_gap", coFloatOrPercent);
    def->label = L("Seam gap");
    def->category = L("Quality");
    def->tooltip = L("In order to reduce the visibility of the seam in a closed loop extrusion, the loop is interrupted and shortened by a specified amount.\n"
                     "This amount can be specified in millimeters or as a percentage of the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(10,true));

    def = this->add("seam_slope_type", coEnum);
    def->label = L("Scarf joint seam (beta)");
    def->category = L("Quality");
    def->tooltip = L("Use scarf joint to minimize seam visibility and increase seam strength.");
    def->enum_keys_map = &ConfigOptionEnum<SeamScarfType>::get_enum_values();
    def->enum_values.push_back("none");
    def->enum_values.push_back("external");
    def->enum_values.push_back("all");
    def->enum_labels.push_back(L("None"));
    def->enum_labels.push_back(L("Contour"));
    def->enum_labels.push_back(L("Contour and hole"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SeamScarfType>(SeamScarfType::None));

    def = this->add("seam_slope_conditional", coBool);
    def->label = L("Conditional scarf joint");
    def->category = L("Quality");
    def->tooltip = L("Apply scarf joints only to smooth perimeters where traditional seams do not conceal the seams at sharp corners effectively.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("scarf_angle_threshold", coInt);
    def->label = L("Conditional angle threshold");
    def->category = L("Quality");
    def->tooltip = L(
        "This option sets the threshold angle for applying a conditional scarf joint seam.\nIf the maximum angle within the perimeter loop "
        "exceeds this value (indicating the absence of sharp corners), a scarf joint seam will be used.");
    def->mode = comAdvanced;
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 180;
    def->set_default_value(new ConfigOptionInt(155));

    def = this->add("scarf_overhang_threshold", coPercent);
    def->label = L("Conditional overhang threshold");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip  = L("This option determines the overhang threshold for the application of scarf joint seams. If the unsupported portion "
                       "of the perimeter is less than this threshold, scarf joint seams will be applied. The threshold is a percentage "
                       "of the external wall's width. Due to performance considerations, the degree of overhang is estimated.");
    def->sidetext = "%";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(40));

    def = this->add("scarf_joint_speed", coFloatOrPercent);
    def->label = L("Scarf joint speed");
    def->category = L("Quality");
    def->tooltip  = L(
        "This option sets the printing speed for scarf joints. It is recommended to print scarf joints at a slow speed (less than 100 "
         "mm/s). It's also advisable to enable 'Extrusion rate smoothing' if the set speed varies significantly from the speed of the "
         "outer or inner walls.\n\nIf the speed specified here is higher than the speed of the outer or inner walls, the printer will default "
         "to the slower of the two speeds. When specified as a percentage (e.g., 80%), the speed is calculated based on the respective "
         "outer or inner wall speed.");
    def->sidetext = L("mm/s or %");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(100, true));

    def = this->add("scarf_joint_flow_ratio", coFloat);
    def->label = L("Scarf joint flow ratio");
    def->category = L("Quality");
    def->tooltip = L("This factor affects the amount of material for scarf joints.");
    def->mode = comExpert;
    def->min = 0;
    def->max = 2;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("seam_slope_start_height", coFloatOrPercent);
    def->label = L("Scarf start height");
    def->category = L("Quality");
    def->tooltip = L("Start height of the scarf.\n"
                     "This amount can be specified in millimeters or as a percentage of the current layer height.");
    def->sidetext = L("mm or %");
    def->ratio_over = "layer_height";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0, false));

    def = this->add("seam_slope_entire_loop", coBool);
    def->label = L("Scarf around entire wall");
    def->category = L("Quality");
    def->tooltip = L("The scarf extends to the entire length of the wall.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("seam_slope_min_length", coFloat);
    def->label = L("Scarf length");
    def->category = L("Quality");
    def->tooltip = L("Length of the scarf. Setting this parameter to zero effectively disables the scarf.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(20));

    def = this->add("seam_slope_steps", coInt);
    def->label = L("Scarf steps");
    def->category = L("Quality");
    def->tooltip = L("Minimum number of segments of each scarf.");
    def->min = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(10));

    def = this->add("seam_slope_inner_walls", coBool);
    def->label = L("Scarf joint for inner walls");
    def->category = L("Quality");
    def->tooltip = L("Use scarf joint for inner walls as well.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("role_based_wipe_speed", coBool);
    def->label = L("Role based wipe speed");
    def->category = L("Speed");
    def->tooltip = L("The wipe speed is determined by the speed of the current extrusion role. "
                     "e.g. if a wipe action is executed immediately following an outer wall extrusion, the speed of the outer wall extrusion will be utilized for the wipe action.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));
    
    def = this->add("wipe_on_loops", coBool);
    def->label = L("Wipe on loops");
    def->category = L("Quality");
    def->tooltip = L("To minimize the visibility of the seam in a closed loop extrusion, a small inward movement is executed before the extruder leaves the loop.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_inward", coBool);
    def->label = L("Wipe inward");
    def->category = L("Quality");
    def->tooltip = L("Applies only to external walls, including hole boundaries. Moves the hot nozzle toward the "
                     "inner walls during wiping to reduce reheating of freshly printed plastic and seam marks.\n\n"
                     "Especially useful at layer heights below 0.1 mm, where wipe marks are more visible.\n\n"
                     "Uses the regular wipe where the outer wall has no adjacent inner wall, such as in single-wall "
                     "areas, or if no supported inward path can be found, for example at tight corners or seam gaps.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_inward_distance", coFloatOrPercent);
    def->label = L("Wipe inward distance");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("The distance the wipe path is shifted away from the external perimeter, specified in millimeters "
                     "or as a percentage of the actual outer-wall extrusion width.\n\n"
                     "For example, 50% shifts the path by half of the outer-wall width. The effective offset is limited "
                     "by both the actual outer-wall width and the available spacing to the adjacent wall, so values "
                     "above 100% or an equivalent absolute distance have no additional effect. "
                     "Set to 0 to disable the offset.\n\n"
                     "With Outer/Inner or Inner/Outer/Inner wall order, the offset is limited to 50% of the actual "
                     "outer-wall width because the adjacent inner wall is printed after the outer wall. "
                     "This also applies to equivalent distances specified in millimeters.");
    def->sidetext = L("mm or %");
    def->ratio_over = "outer_wall_line_width";
    def->min = 0;
    def->max = 100;
    def->max_literal = 2; // Orca: G-code generation also clamps literal values to the actual outer-wall width.
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloatOrPercent(50, true));

    def = this->add("wipe_before_external_loop", coBool);
    def->label = L("Wipe before external loop");
    def->category = L("Quality");
    def->tooltip = L("To minimize visibility of potential overextrusion at the start of an external perimeter when printing with "
                     "Outer/Inner or Inner/Outer/Inner wall print order, the de-retraction is performed slightly on the inside from the "
                     "start of the external perimeter. That way any potential over extrusion is hidden from the outside surface.\n\n"
                     "This is useful when printing with Outer/Inner or Inner/Outer/Inner wall print order as in these modes it is more likely "
                     "an external perimeter is printed immediately after a de-retraction move.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("retract_after_outer_wall", coBool);
    def->label = L("Retract after outer wall");
    def->category = L("Quality");
    def->tooltip = L("Always retract when the nozzle leaves an outer wall, even if the travel is shorter than the "
                     "travel distance threshold.\n\n"
                     "Without a retraction, a very short travel, for example to gap infill inside a thin wall, can drag "
                     "the end of the outer wall inward and leave a visible dent at the seam.");
    // Orca: on for everyone, hidden from the regular UI until long-term tests settle it.
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("wipe_speed", coFloatOrPercent);
    def->label = L("Wipe speed");
    def->category = L("Speed");
    def->tooltip = L("The wipe speed is determined by the speed setting specified in this configuration. "
                     "If the value is expressed as a percentage (e.g. 80%), it will be calculated based on the travel speed setting above.");
    def->sidetext = L("mm/s or %");
    def->ratio_over = "travel_speed";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(80,true));

    def = this->add("skirt_distance", coFloat);
    def->label = L("Skirt distance");
    def->tooltip = L("This is the distance from the skirt to the brim or the object.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 60;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2));

    def = this->add("skirt_start_angle", coFloat);
    def->label = L("Skirt start point");
    def->category = L("Support");
    def->tooltip = L("Angle from the object center to skirt start point. Zero is the most right position, counter clockwise is positive angle.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = -180;
    def->max = 180;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(-135));

    def = this->add("skirt_height", coInt);
    def->label = L("Skirt height");
    def->tooltip = L("Number of skirt layers: usually only one");
    def->sidetext = L("layers");
    def->mode = comSimple;
    def->max = 10000;
    def->set_default_value(new ConfigOptionInt(1));
    
    def = this->add("single_loop_draft_shield", coBool);
    def->label = L("Single loop after first layer");
    def->tooltip = L("Limits the skirt/draft shield loops to one wall after the first layer. This is useful, on occasion, to conserve filament but may cause the draft shield/skirt to warp / crack.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("draft_shield", coEnum);
    def->label = L("Draft shield");
    def->tooltip = L("A draft shield is useful to protect an ABS or ASA print from warping and detaching from print bed due to wind draft. "
                     "It is usually needed only with open frame printers, i.e. without an enclosure.\n\n"
                     "Enabled = skirt is as tall as the highest printed object. Otherwise 'Skirt height' is used.");
    def->enum_keys_map = &ConfigOptionEnum<DraftShield>::get_enum_values();
    def->enum_values.push_back("disabled");
    def->enum_values.push_back("enabled");
    def->enum_labels.push_back(L("Disabled"));
    def->enum_labels.push_back(L("Enabled"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<DraftShield>(dsDisabled));

    def = this->add("skirt_type", coEnum);
    def->label = L("Skirt type");
    def->full_label = L("Skirt type");
    def->tooltip = L("Combined - single skirt for all objects, Per object - individual object skirt.");
    def->enum_keys_map = &ConfigOptionEnum<SkirtType>::get_enum_values();
    def->enum_values.push_back("combined");
    def->enum_values.push_back("perobject");
    def->enum_labels.push_back(L("Combined"));
    def->enum_labels.push_back(L("Per object"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SkirtType>(stCombined));
    
    def = this->add("skirt_loops", coInt);
    def->label = L("Skirt loops");
    def->full_label = L("Skirt loops");
    def->tooltip = L("This is the number of loops for the skirt. 0 means the skirt is disabled.");
    def->min = 0;
    def->max = 10;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("skirt_speed", coFloat);
    def->label = L("Skirt speed");
    def->full_label = L("Skirt speed");
    def->tooltip = L("Speed of skirt, in mm/s. Zero means use default layer extrusion speed.");
    def->min = 0;
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(50.0));

    def = this->add("min_skirt_length", coFloat);
    def->label = L("Skirt minimum extrusion length");
    def->full_label = L("Skirt minimum extrusion length");
    def->tooltip = L("Minimum filament extrusion length in mm when printing the skirt. Zero means this feature is disabled.\n\n"
                     "Using a non-zero value is useful if the printer is set up to print without a prime line.\n"
                     "Final number of loops is not taking into account while arranging or validating objects distance. Increase loop number in such case.");
    def->min = 0;
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("slow_down_layer_time", coFloats);
    def->label = L("Layer time");
    def->tooltip = L("The printing speed in exported G-code will be slowed down when the estimated layer time is "
                     "shorter than this value in order to get better cooling for these layers.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->max = 1000;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloats { 5.0f });

    def = this->add("minimum_sparse_infill_area", coFloat);
    def->label = L("Minimum sparse infill threshold");
    def->category = L("Strength");
    def->tooltip = L("Sparse infill areas which are smaller than this threshold value are replaced by internal solid infill.");
    def->sidetext = L(u8"mm²");	// square millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(15));

    def = this->add("internal_solid_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Internal solid infill");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print internal solid infill.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("top_surface_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Top surface");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print top surface.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("bottom_surface_filament_id", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Bottom surface");
    def->category = L("Extruders");
    def->tooltip = L("Filament to print bottom surface.\n\"Default\" uses the active object/part filament.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("internal_solid_infill_line_width", coFloatOrPercent);
    def->label = L("Internal solid infill");
    def->category = L("Quality");
    def->tooltip = L("Line width of internal solid infill. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("internal_solid_infill_speed", coFloats);
    def->label = L("Internal solid infill");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for internal solid infill, not including the top or bottom surface.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{100});

    def = this->add("spiral_mode", coBool);
    def->label = L("Spiral vase");
    def->tooltip = L("This enables spiraling, which smooths out the Z moves of the outer contour and turns a solid model into a single walled print with solid bottom layers. The final generated model has no seam. Global Spiral vase overrides height-range spiral modifiers.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("spiral_mode_smooth", coBool);
    def->label = L("Smooth Spiral");
    def->tooltip = L("Smooth Spiral smooths out X and Y moves as well, "
                     "resulting in no visible seam at all, even in the XY directions on walls that are not vertical.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("spiral_mode_max_xy_smoothing", coFloatOrPercent);
    def->label = L("Max XY Smoothing");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Maximum distance to move points in XY to try to achieve a smooth spiral. "
                     "If expressed as a %, it will be computed over nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(200, true));

    def = this->add("spiral_starting_flow_ratio", coFloat);
    def->label = L("Spiral starting flow ratio");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Sets the starting flow ratio while transitioning from the last bottom layer to the spiral. "
                    "Normally the spiral transition scales the flow ratio from 0% to 100% during the first loop "
                    "which can in some cases lead to under extrusion at the start of the spiral.");
    def->min = 0;
    def->max = 1;
    def->set_default_value(new ConfigOptionFloat(0));
    def->mode = comAdvanced;

    def = this->add("spiral_finishing_flow_ratio", coFloat);
    def->label = L("Spiral finishing flow ratio");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Sets the finishing flow ratio while ending the spiral. "
                    "Normally the spiral transition scales the flow ratio from 100% to 0% during the last loop "
                    "which can in some cases lead to under extrusion at the end of the spiral.");
    def->min = 0;
    def->max = 1;
    def->set_default_value(new ConfigOptionFloat(0));
    def->mode = comAdvanced;

    def = this->add("timelapse_type", coEnum);
    def->label = L("Timelapse");
    def->tooltip = L("If smooth or traditional mode is selected, a timelapse video will be generated for each print. After each layer is printed, a snapshot is taken with the chamber camera. All of these snapshots are composed into a timelapse video when printing completes.\n\nIf smooth mode is selected, the toolhead will move to the excess chute after each layer is printed and then take a snapshot. Since the melt filament may leak from the nozzle during the process of taking a snapshot, a prime tower is required for smooth mode to wipe the nozzle.");
    def->enum_keys_map = &ConfigOptionEnum<TimelapseType>::get_enum_values();
    def->enum_values.emplace_back("0");
    def->enum_values.emplace_back("1");
    def->enum_labels.emplace_back(L("Traditional"));
    def->enum_labels.emplace_back(L("Smooth"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<TimelapseType>(tlTraditional));

    // Farthest-point timelapse. Corexy-only refinement layered on top of the existing
    // timelapse_type: when enabled the traditional-mode snapshot is
    // taken at the extrusion point farthest from the camera (0,0) instead of traveling to a safe/chute
    // position. Gated in GCode::process_layer by timelapse_type==tlTraditional && printer_structure!=psI3,
    // so it is inert for i3 (A1/A2L) printers and whenever the toggle is off (default false → every
    // existing printer's g-code is byte-identical). Only H2C/H2D machine profiles set it =1.
    def = this->add("farthest_point_timelapse", coBool);
    def->label = L("Farthest point timelapse");
    def->tooltip = L("When enabled, the timelapse snapshot is taken at the farthest point from camera "
                     "instead of traveling to the wipe tower or excess chute. "
                     "Only effective in traditional timelapse mode on non-I3 printers.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("standby_temperature_delta", coInt);
    def->label = L("Temperature variation");
    // TRN PrintSettings : "Ooze prevention" > "Temperature variation"
    def->tooltip = L("Temperature difference to be applied when an extruder is not active. "
                     "The value is not used when 'idle_temperature' in filament settings "
                     "is set to non-zero value.");
    def->sidetext = L(u8"\u2206\u2103" /* ∆°C */);	// delta degrees Celsius, CIS languages need translation
    def->min = -max_temp;
    def->max = max_temp;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(-5));

    def = this->add("preheat_time", coFloat);
    def->label = L("Preheat time");
    def->tooltip = L("To reduce the waiting time after tool change, Orca can preheat the next tool while the current tool is still in use. "
                     "This setting specifies the time in seconds to preheat the next tool. Orca will insert a M104 command to preheat the tool in advance.");
    def->sidetext = L_CONTEXT("s", "second");	// seconds, CIS languages need translation
    def->min = 0;
    def->max = 120;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(30.0));

    def = this->add("preheat_steps", coInt);
    def->label = L("Preheat steps");
    def->tooltip = L("Insert multiple preheat commands (e.g. M104.1). Only useful for Prusa XL. For other printers, please set it to 1.");
    //def->sidetext = "";
    def->min = 1;
    def->max = 10;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInt(1));


    def = this->add("file_start_gcode", coString);
    def->label = L("File header G-code");
    def->tooltip = L("G-code written at the very top of the output file, before any other content. "
                     "Useful for adding metadata that printer firmware reads from the first lines of the file "
                     "(e.g. estimated print time, filament usage). "
                     "Supports placeholders like {print_time_total_sec}, {print_time_day}, {print_time_hour}, {print_time_minute}, {print_time_sec} and {used_filament_length}.");
    def->multiline = true;
    def->full_width = true;
    def->height = 8;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("machine_start_gcode", coString);
    def->label = L("Start G-code");
    def->tooltip = L("G-code added when starting a print.");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("G28 ; home all axes\nG1 Z5 F5000 ; lift nozzle\n"));

    def = this->add("filament_start_gcode", coStrings);
    def->label = L("Start G-code");
    def->tooltip = L("G-code added when the printer starts using this filament");
    def->multiline = true;
    def->full_width = true;
    def->height = 12;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings { " " });

    def = this->add("single_extruder_multi_material", coBool);
    def->label = L("Single Extruder Multi Material");
    def->tooltip = L("Use single nozzle to print multi filament.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("lane_feeds", coString);
    def->label = L("Toolhead each lane feeds");
    def->tooltip = L("For a printer where a toolhead is fed from more than one lane, by a filament switcher (MMU, AFC) or by a nozzle rack's own feeder. "
                     "List the toolhead each lane feeds, in lane order, separated by commas. "
                     "Toolheads are numbered from 1: 1 is the first toolhead (T0 or extruder in the firmware). "
                     "Example: 1,1,2,3,4 means lanes 1 and 2 feed toolhead 1 and lanes 3 to 5 feed toolheads 2 to 4. "
                     "An entry for a toolhead that holds several nozzles can add a colon and the position of the nozzle, counted from 1, as in 1:3. "
                     "On a printer with several toolheads, filament 1 prints from lane 1, filament 2 from lane 2 and so on, each on the toolhead its lane feeds. "
                     "Flushing volumes are then used when a toolhead changes filament. "
                     "Leave empty when lane 1 feeds toolhead 1, lane 2 feeds toolhead 2 and so on, "
                     "or when any lane can feed any toolhead and the filament grouping picks the toolhead for each filament.");
    // A setting edited with a button shows a reset arrow only with this flag.
    def->gui_flags = "serialized";
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString(""));

    // IDEX/IQEX (independent X extruder) — parallel printing support for IDEX/IQEX printers.
    // Every key in this group is read at slice time from m_config, and the two per-plate process
    // keys (imex_parallel_mode, imex_head_filament_map) round-trip through the 3MF's
    // model_settings.config plate metadata, so none of them needs to appear in the exported
    // g-code. They all carry non-nil defaults, so emitting them would add a line to every
    // printer's dump. Kept out of the g-code config block (banned_keys).
    def = this->add("is_imex", coBool);
    def->label = L("IDEX/IQEX Printer");
    def->tooltip = L("Enable parallel printing for printers with multiple independent carriages (IDEX, IQEX, and similar).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    // Firmware-managed zones: slice the primary zone's contents at bed origin (0,0)
    // so a center-origin printer firmware can apply its own copy/mirror offsets to
    // each toolhead. The slicer's zone overlay, placement check, and mode signaling
    // are unchanged; only the gcode emission frame shifts.
    def = this->add("imex_firmware_managed_zones", coBool);
    def->label = L("Firmware-managed zones");
    def->tooltip = L("When enabled, the slicer emits G-code with the primary zone's "
                     "contents centered on bed origin (0,0). The printer firmware is "
                     "responsible for placing copies/mirrors at each physical zone "
                     "position. Enable only on printers whose firmware applies its own "
                     "zone offsets in copy/mirror mode (e.g. RepRapFirmware IDEX "
                     "duplication mode). Has no effect in Primary mode.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("imex_gantry_count", coInt);
    def->label = L("Gantry Count");
    def->tooltip = L("Number of independent Y-axis gantries. 1 for IDEX/single-rail IQEX. 2 for dual-gantry systems (divides bed into rows).");
    def->min = 1;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("imex_tools_per_gantry", coInt);
    def->label = L("Tools per Gantry");
    def->tooltip = L("Number of independent toolheads per gantry along X. 2 for IDEX-style.");
    def->min = 1;
    def->max = 4;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(2));

    def = this->add("imex_tool_layout", coEnum);
    def->label = L("Tool 1 Position");
    def->tooltip = L("Physical position on the bed where tool T1 is located. "
                     "Determines how tool indices map to bed zones. "
                     "For single-gantry setups (IDEX) only left/right matters; "
                     "for dual-gantry setups (IQEX) all four corners are selectable "
                     "(front = lower Y / near the operator, rear = higher Y / back of machine).");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<ImexToolLayout>::get_enum_values();
    def->enum_values.push_back("front-left");
    def->enum_values.push_back("front-right");
    def->enum_values.push_back("rear-left");
    def->enum_values.push_back("rear-right");
    def->enum_labels.push_back(L("Front-left"));
    def->enum_labels.push_back(L("Front-right"));
    def->enum_labels.push_back(L("Rear-left"));
    def->enum_labels.push_back(L("Rear-right"));
    def->set_default_value(new ConfigOptionEnum<ImexToolLayout>(ImexToolLayout::FrontLeft));

    def = this->add("imex_nozzle_clearance_x", coFloat);
    def->label = L("Nozzle Clearance X");
    def->tooltip = L("Distance (mm) from the nozzle to the collision-side carriage edge in X. Used to calculate the width of the collision exclusion strip at each X boundary.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(30.0));

    def = this->add("imex_nozzle_clearance_y", coFloat);
    def->label = L("Nozzle Clearance Y");
    def->tooltip = L("Distance (mm) from the nozzle to the collision-side carriage edge in Y. Used to calculate the width of the collision exclusion strip at each Y boundary.");
    def->sidetext = L("mm");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(30.0));

    def = this->add("imex_carriage_margin", coFloat);
    def->label = L("Safety Margin");
    def->tooltip = L("Non-blocking advisory clearance strip (mm) drawn inside the primary zone at each carriage boundary. Parts placed within this strip will still slice; it is a visual reminder to leave extra clearance near the zone edge.");
    def->sidetext = L("mm");
    def->min = 0;
    def->max = 200;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("imex_viz_theme", coEnum);
    def->label = L("Visualization Theme");
    def->tooltip = L("Color theme for IDEX/IQEX bed zone visualization. Choose a colorblind-friendly theme if needed.");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<ImexVizTheme>::get_enum_values();
    def->enum_values.push_back("standard");
    def->enum_values.push_back("deuteranopia");
    def->enum_values.push_back("tritanopia");
    def->enum_values.push_back("high_contrast");
    def->enum_labels.push_back(L("Standard"));
    def->enum_labels.push_back(L("Deuteranopia / Protanopia (red-green)"));
    def->enum_labels.push_back(L("Tritanopia (blue-yellow)"));
    def->enum_labels.push_back(L("High Contrast"));
    def->set_default_value(new ConfigOptionEnum<ImexVizTheme>(ImexVizTheme::Standard));

    def = this->add("imex_parallel_mode", coString);
    def->label = L("IDEX/IQEX Print Mode");
    def->tooltip = L("Name of the active IDEX/IQEX parallel print mode, or \"primary\" for single-carriage printing. Requires IDEX/IQEX Printer enabled in the Printer preset (Printer \u2192 Multimaterial \u2192 IDEX/IQEX Configuration).");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString("primary"));

    def = this->add("imex_head_filament_map", coString);
    def->label = L("IDEX/IQEX head filament map");
    def->tooltip = L("Per-plate override mapping physical heads to filament slots "
                     "(1-based). Empty means each head uses the first filament that the "
                     "printer's physical extruder map routes to it.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("imex_mode_names", coStrings);
    def->label = L("IDEX/IQEX Mode Names");
    def->tooltip = L("Display names for each user-defined IDEX/IQEX parallel print mode.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("imex_mode_active_tools", coStrings);
    def->label = L("IDEX/IQEX Mode Active Tools");
    def->tooltip = L("Tool role assignments for each mode. Format: \"idx:P,idx:C,idx:M\" where P=Primary, C=Copy, M=Mirror (e.g. \"0:P,1:C,2:M,3:M\"). Managed by the IDEX/IQEX Modes editor in the Printer preset.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("imex_mode_gcodes", coStrings);
    def->label = L("IDEX/IQEX Mode G-codes");
    def->tooltip = L("G-code or macro call to inject at print start for each mode.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("manual_filament_change", coBool);
    def->label = L("Manual Filament Change");
    def->tooltip = L("Enable this option to omit the custom Change filament G-code only at the beginning of the print. "
                    "The tool change command (e.g., T0) will be skipped throughout the entire print. "
                    "This is useful for manual multi-material printing, where we use M600/PAUSE to trigger the manual filament change action.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_tower_type", coEnum);
    def->label = L("Wipe tower type");
    def->tooltip = L("Choose the wipe tower implementation for multi-material prints. Type 1 is recommended for Bambu and Qidi printers with a filament cutter. Type 2 offers better compatibility with multi-tool and MMU printers and provide overall better compatibility.");
    def->enum_keys_map = &ConfigOptionEnum<WipeTowerType>::get_enum_values();
    def->enum_values.emplace_back("type1");
    def->enum_values.emplace_back("type2");
    def->enum_labels.emplace_back(L("Type 1"));
    def->enum_labels.emplace_back(L("Type 2"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<WipeTowerType>(WipeTowerType::Type2));

    def = this->add("purge_in_prime_tower", coBool);
    def->label = L("Purge in prime tower");
    def->tooltip = L("Purge remaining filament into prime tower.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("enable_filament_ramming", coBool);
    def->label = L("Enable filament ramming");
    def->tooltip = L("Enable filament ramming");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("tool_change_on_wipe_tower", coBool);
    def->label = L("Tool change on wipe tower");
    def->tooltip = L("Force the toolhead to travel to the wipe tower before issuing the tool change command (Tx).\n\n"
                     "Only relevant for multi-extruder (multi-toolhead) printers using a Type 2 wipe tower. "
                     "By default Orca skips the travel on multi-toolhead machines because the firmware handles the head swap, "
                     "which can result in the Tx command being issued above the printed part. "
                     "Enable this option if you want the tool change to always be issued above the wipe tower instead.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wait_for_temp_on_wipe_tower", coBool);
    def->label = L("Wait for temperature on wipe tower");
    def->tooltip = L("Pick up the new tool without waiting for it to reach printing temperature, travel to the wipe "
                     "tower, and wait for the temperature there, right before purging. Ooze from the heat-up lands on "
                     "the tower instead of the model, and the travel overlaps with the heating.\n\n"
                     "Only relevant for multi-extruder (multi-toolhead) printers using a Type 2 wipe tower. "
                     "The firmware or tool change macro must not wait for the temperature itself. "
                     "When disabled, the temperature wait is issued right after the tool change command.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));


    def = this->add("wipe_tower_no_sparse_layers", coBool);
    def->label = L("No sparse layers (beta)");
    def->tooltip = L("If enabled, the wipe tower will not be printed on layers with no tool changes. "
                    "On layers with a tool change, extruder will travel downward to print the wipe tower, "
                    "so the tower ends up below the model and the toolhead has to reach down to it. "
                    "Layouts where that would collide with an already printed object are rejected. "
                    "Has no effect with smooth timelapse or clumping detection, which need a tower on every layer.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_tower_sparse_layers_combination", coBool);
    def->label = L("Combine sparse layers");
    def->tooltip = L("If enabled, consecutive layers on which the prime tower has no filament change are printed as a single "
                     "thicker tower layer instead of one thin layer each, the same way infill combination merges sparse infill. "
                     "The merged layer is printed at the top of the run, at the height of everything it covers.\n\n"
                     "Only whole layers are merged, and never past the maximum layer height of the nozzle printing the tower "
                     "(three quarters of the nozzle diameter when that is left at 0). Two or more layers therefore have to fit "
                     "under that limit before anything changes at all: at a 0.2 mm layer height under a 0.3 mm maximum nothing "
                     "is merged, while at 0.1 mm three layers become one.\n\n"
                     "Unlike \"No sparse layers\" the tower keeps following the model, so the toolhead never has to reach down to it. "
                     "Has no effect with \"No sparse layers\", smooth timelapse or clumping detection, which need a tower on every layer.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("single_extruder_multi_material_priming", coBool);
    def->label = L("Prime all printing extruders");
    def->tooltip = L("If enabled, all printing extruders will be primed at the front edge of the print bed at the start of the print.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("toolchange_ordering", coEnum);
    def->label = L("Toolchange ordering");
    def->category = L("Advanced");
    def->tooltip = L(
        "Determines the order of tool changes on each layer.\n"
        "- Default: Starts with the last used extruder to minimize tool changes.\n"
        "- Cyclic: Uses a fixed tool sequence each layer. This sacrifices speed for better surface quality, as the extra toolchanges allow layers more time to cool."
    );
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<ToolChangeOrderingType>::get_enum_values();
    def->enum_values.emplace_back("default");
    def->enum_values.emplace_back("cyclic");
    def->enum_labels.emplace_back(L("Default"));
    def->enum_labels.emplace_back(L("Cyclic"));
    def->set_default_value(new ConfigOptionEnum<ToolChangeOrderingType>(ToolChangeOrderingType::Default));

    def = this->add("toolchange_cyclic_order", coString);
    def->label = L("Cyclic order");
    def->category = L("Advanced");
    def->tooltip = L(
        "Custom filament sequence used by the cyclic toolchange ordering, as filament numbers separated by commas (e.g. \"3,2,1,4\").\n"
        "Each layer prints its filaments following this sequence; filaments not listed are printed last, in ascending order.\n"
        "Leave empty to cycle through the filaments in ascending order."
    );
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("toolchange_cyclic_first_layer", coBool);
    def->label = L("Apply cyclic order to first layer");
    def->category = L("Advanced");
    def->tooltip = L(
        "Applies the cyclic toolchange order to the first layer as well.\n"
        "By default this is disabled, because the first layer is instead ordered for the best bed "
        "adhesion: filaments that print small, fragile first-layer features are printed last, so the "
        "following tool changes and travel moves are less likely to knock those weakly anchored parts "
        "loose. This first-layer order also honors a custom first layer filament sequence when one is set. "
        "The cyclic order's benefit (extra tool changes give each layer more time to cool) does not apply "
        "to the first layer, which is printed slowly and hot for adhesion.\n"
        "Enable this only if you need the exact same tool sequence on every layer, including the first, at "
        "the cost of that adhesion optimization."
    );
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("toolchange_cyclic_reduce_purge", coBool);
    def->label = L("Optimize tool ordering for reduced purge");
    def->category = L("Advanced");
    def->tooltip = L(
        "With cyclic ordering on a printer whose toolheads are fed from several lanes, the toolheads still print "
        "in the same order on every layer, but a toolhead that prints several of its filaments on a layer starts "
        "with the one it already holds. This saves one lane swap, and its purge, per layer on that toolhead.\n"
        "Its filaments then no longer print at the same point of every layer, which can show as banding on those "
        "filaments only."
    );
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("slice_closing_radius", coFloat);
    def->label = L("Slice gap closing radius");
    def->category = L("Quality");
    def->tooltip = L("Cracks smaller than 2x gap closing radius are being filled during the triangle mesh slicing. "
        "The gap closing operation may reduce the final print resolution, therefore it is advisable to keep the value reasonably low.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.049));

    def = this->add("slicing_mode", coEnum);
    def->label = L("Slicing Mode");
    def->category = L("Others");
    def->tooltip = L("Use \"Even-odd\" for 3DLabPrint airplane models. Use \"Close holes\" to close all holes in the model.");
    def->enum_keys_map = &ConfigOptionEnum<SlicingMode>::get_enum_values();
    def->enum_values.push_back("regular");
    def->enum_values.push_back("even_odd");
    def->enum_values.push_back("close_holes");
    def->enum_labels.push_back(L("Regular"));
    def->enum_labels.push_back(L("Even-odd"));
    def->enum_labels.push_back(L("Close holes"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SlicingMode>(SlicingMode::Regular));

    def = this->add("z_offset", coFloat);
    def->label = L("Z offset");
    def->tooltip = L("This value will be added (or subtracted) from all the Z coordinates "
                   "in the output G-code. It is used to compensate for bad Z endstop position: "
                   "for example, if your endstop zero actually leaves the nozzle 0.3mm far "
                   "from the print bed, set this to -0.3 (or fix your endstop).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));
    
    def = this->add("enable_support", coBool);
    //BBS: remove material behind support
    def->label = L("Enable support");
    def->category = L("Support");
    def->tooltip = L("This enables support generation.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_type", coEnum);
    def->label = L("Type");
    def->category = L("Support");
    def->tooltip = L("Normal (auto) and Tree (auto) are used to generate support automatically. "
                     "If Normal (manual) or Tree (manual) is selected, only support enforcers are generated.");
    def->enum_keys_map = &ConfigOptionEnum<SupportType>::get_enum_values();
    def->enum_values.push_back("normal(auto)");
    def->enum_values.push_back("tree(auto)");
    def->enum_values.push_back("normal(manual)");
    def->enum_values.push_back("tree(manual)");
    def->enum_labels.push_back(L("Normal (auto)"));
    def->enum_labels.push_back(L("Tree (auto)"));
    def->enum_labels.push_back(L("Normal (manual)"));
    def->enum_labels.push_back(L("Tree (manual)"));
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionEnum<SupportType>(stNormalAuto));

    def = this->add("support_object_xy_distance", coFloat);
    def->label = L("Support/object XY distance");
    def->category = L("Support");
    def->tooltip = L("This controls the XY separation between an object and its support.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    //Support with too small spacing may touch the object and difficult to remove.
    def->set_default_value(new ConfigOptionFloat(0.35));

    def = this->add("support_object_first_layer_gap", coFloat);
    def->label = L("Support/object first layer gap");
    def->category = L("Support");
    def->tooltip = L("XY separation between an object and its support at the first layer.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    //Support with too small spacing may touch the object and difficult to remove.
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("support_angle", coFloat);
    def->label = L("Pattern angle");
    def->category = L("Support");
    def->tooltip = L("Use this setting to rotate the support pattern on the horizontal plane.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 359;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("support_on_build_plate_only", coBool);
    def->label = L("On build plate only");
    def->category = L("Support");
    def->tooltip = L("This setting only generates supports that begin on the build plate.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    // BBS
    def           = this->add("support_critical_regions_only", coBool);
    def->label    = L("Support critical regions only");
    def->category = L("Support");
    def->tooltip  = L("Only create support for critical regions including sharp tail, cantilever, etc.");
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_remove_small_overhang", coBool);
    def->label = L("Ignore small overhangs");
    def->category = L("Support");
    def->tooltip = L("Ignore small overhangs that possibly don't require support.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    // BBS: change type to common float.
    // It may be rounded to mulitple layer height when independent_support_layer_height is false.
    def = this->add("support_top_z_distance", coFloat);
    //def->gui_type = ConfigOptionDef::GUIType::f_enum_open;
    def->label = L("Top Z distance");
    def->min = 0;
    def->category = L("Support");
    def->tooltip = L("Z gap between the support\'s top and object.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
//    def->min = 0;
#if 0
    //def->enum_values.push_back("0");
    //def->enum_values.push_back("0.1");
    //def->enum_values.push_back("0.2");
    //def->enum_labels.push_back(L("0 (soluble)"));
    //def->enum_labels.push_back(L("0.1 (semi-detachable)"));
    //def->enum_labels.push_back(L("0.2 (detachable)"));
#endif
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("support_bottom_z_distance", coFloat);
    def->label = L("Bottom Z distance");
    def->category = L("Support");
    def->tooltip = L("Z gap between the object and the support bottom. If Support Top Z Distance is 0 and the bottom has interface layers, this value is ignored and the support is printed in direct contact with the object (no gap).");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("enforce_support_layers", coInt);
    //def->label = L("Enforce support for the first");
    def->category = L("Support");
    //def->tooltip = L("Generate support material for the specified number of layers counting from bottom, "
    //               "regardless of whether normal support material is enabled or not and regardless "
    //               "of any angle threshold. This is useful for getting more adhesion of objects "
    //               "having a very thin or poor footprint on the build plate.");
    def->sidetext = L("layers");
    //def->full_label = L("Enforce support for the first n layers");
    def->min = 0;
    def->max = 5000;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("support_filament", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label    = L("Support/raft base");
    def->category = L("Support");
    def->tooltip = L("Filament to print support base and raft.\n\"Default\" means no specific filament for support and current filament is used.");
    def->min = 0;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("support_interface_not_for_body",coBool);
    def->label    = L("Avoid interface filament for base");
    def->category = L("Support");
    def->tooltip = L("Avoid using support interface filament to print support base if possible.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_line_width", coFloatOrPercent);
    def->label = L("Support");
    def->category = L("Quality");
    def->tooltip = L("Line width of support. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("support_interface_loop_pattern", coBool);
    def->label = L("Loop pattern interface");
    def->category = L("Support");
    def->tooltip = L("This covers the top contact layer of the supports with loops.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_interface_filament", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label    = L("Support/raft interface");
    def->category = L("Support");
    def->tooltip = L("Filament to print support interface.\n\"Default\" means no specific filament for support interface and current filament is used.");
    def->min = 0;
    // BBS
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInt(0));

    auto support_interface_top_layers = def = this->add("support_interface_top_layers", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Top interface layers");
    def->category = L("Support");
    def->tooltip = L("This is the number of top interface layers.");
    def->sidetext = L("layers");
    def->min = 0;
    def->enum_values.push_back("0");
    def->enum_values.push_back("1");
    def->enum_values.push_back("2");
    def->enum_values.push_back("3");
    def->enum_labels.push_back("0");
    def->enum_labels.push_back("1");
    def->enum_labels.push_back("2");
    def->enum_labels.push_back("3");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("support_interface_bottom_layers", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Bottom interface layers");
    def->category = L("Support");
    def->tooltip = L("Number of bottom interface layers.");
    def->sidetext = L("layers");
    def->min = -1;
    def->enum_values.push_back("-1");
    append(def->enum_values, support_interface_top_layers->enum_values);
    def->enum_labels.push_back(L("Same as top"));
    append(def->enum_labels, support_interface_top_layers->enum_labels);
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("support_interface_spacing", coFloat);
    def->label = L("Top interface spacing");
    def->category = L("Support");
    def->tooltip = L("Spacing of interface lines. Zero means solid interface.\n"
                     "Force using solid interface when support ironing is enabled.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    //BBS
    def = this->add("support_bottom_interface_spacing", coFloat);
    def->label = L("Bottom interface spacing");
    def->category = L("Support");
    def->tooltip = L("This is the spacing of bottom interface lines. 0 means solid interface.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("support_interface_speed", coFloats);
    def->label = L("Support interface");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for support interfaces.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{80});

    def = this->add("support_base_pattern", coEnum);
    def->label = L("Base pattern");
    def->category = L("Support");
    def->tooltip = L("Line pattern of support.\n\n"
                     "The Default option for Tree supports is Hollow, which means no base pattern. "
                     "For other support types, the Default option is the Rectilinear pattern.\n\n"
                     "NOTE: For Organic supports, the two walls are supported only with the Hollow/Default base pattern. "
                     "The Lightning base pattern is supported only by Tree Slim/Strong/Hybrid supports. "
                     "For the other support types, the Rectilinear will be used instead of Lightning.");
    def->enum_keys_map = &ConfigOptionEnum<SupportMaterialPattern>::get_enum_values();
    def->enum_values.push_back("default");
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("rectilinear-grid");
    def->enum_values.push_back("honeycomb");
    def->enum_values.push_back("lightning");
    def->enum_values.push_back("hollow");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Rectilinear grid"));
    def->enum_labels.push_back(L("Honeycomb"));
    def->enum_labels.push_back(L("Lightning"));
    def->enum_labels.push_back(L("Hollow"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialPattern>(smpDefault));

    def = this->add("support_interface_pattern", coEnum);
    def->label = L("Interface pattern");
    def->category = L("Support");
    def->tooltip = L("This is the line pattern for support interfaces. The default pattern for non-soluble support interfaces is Rectilinear while the default pattern for soluble support interfaces is Concentric.");
    def->enum_keys_map = &ConfigOptionEnum<SupportMaterialInterfacePattern>::get_enum_values();
    def->enum_values.push_back("auto");
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("concentric");
	def->enum_values.push_back("spiralinset");
    def->enum_values.push_back("rectilinear_interlaced");
    def->enum_values.push_back("grid");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Concentric"));
	def->enum_labels.push_back(L("Spiral Inset"));
    def->enum_labels.push_back(L("Rectilinear Interlaced"));
    def->enum_labels.push_back(L("Grid"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialInterfacePattern>(smipAuto));

    def = this->add("support_base_pattern_spacing", coFloat);
    def->label = L("Base pattern spacing");
    def->category = L("Support");
    def->tooltip = L("This determines the spacing between support lines.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.5));

    def = this->add("support_expansion", coFloat);
    def->label = L("Normal support expansion");
    def->category = L("Support");
    def->tooltip = L("Expand (+) or shrink (-) the horizontal span of normal support.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("support_speed", coFloats);
    def->label = L("Support");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for support.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{ 80 });

    def = this->add("support_style", coEnum);
    def->label = L("Style");
    def->category = L("Support");
    def->tooltip = L("Style and shape of the support.\n\n"
                     "For normal support, projecting the supports into a regular grid "
                     "will create more stable supports (default), while snug support towers will save material and reduce "
                     "object scarring.\n\n"
                     "For tree support, slim and organic style will merge branches more aggressively and save "
                     "a lot of material (default organic), while hybrid style will create similar structure to normal support "
                     "under large flat overhangs.");
    def->enum_keys_map = &ConfigOptionEnum<SupportMaterialStyle>::get_enum_values();
    def->enum_values.push_back("default");
    def->enum_values.push_back("grid");
    def->enum_values.push_back("snug");
    def->enum_values.push_back("organic");
    def->enum_values.push_back("tree_slim");
    def->enum_values.push_back("tree_strong");
    def->enum_values.push_back("tree_hybrid");
    def->enum_labels.push_back(L("Default (Grid/Organic)"));
    def->enum_labels.push_back(L("Grid"));
    def->enum_labels.push_back(L("Snug"));
    def->enum_labels.push_back(L("Organic"));
    def->enum_labels.push_back(L("Tree Slim"));
    def->enum_labels.push_back(L("Tree Strong"));
    def->enum_labels.push_back(L("Tree Hybrid"));

    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SupportMaterialStyle>(smsDefault));

    def = this->add("independent_support_layer_height", coBool);
    def->label = L("Independent support layer height");
    def->category = L("Support");
    def->tooltip = L("Support layer uses layer height independent with object layer. This is to support customizing Z-gap and save print time. "
                     "This option will be invalid when the prime tower is enabled.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_threshold_angle", coInt);
    def->label = L("Threshold angle");
    def->category = L("Support");
    def->tooltip = L("Support will be generated for overhangs whose slope angle is below the threshold. The smaller this value is, the steeper the overhang that can be printed without support.\n\nNote: If set to 0, normal supports use the Threshold overlap instead, while tree supports fall back to a default value of 30.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 90;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionInt(30));

    def = this->add("support_threshold_overlap", coFloatOrPercent);
    def->label = L("Threshold overlap");
    def->category = L("Support");
    def->tooltip = L("If threshold angle is zero, support will be generated for overhangs whose overlap is below the threshold. The smaller this value is, the steeper the overhang that can be printed without support.");
    def->sidetext = L("mm or %");
    def->min = 0;
    def->max = 100;
    def->max_literal = 0.5;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloatOrPercent(50., true));

    def = this->add("build_plate_tilt_x", coFloat);
    def->label = L("Build plate tilt X");
    def->category = L("Support");
    def->tooltip = L("Tilt angle of the build plate along the X axis. "
                     "A positive value tilts the plate so the +X side is higher, shifting gravity toward -X and increasing overhangs on the +X side. "
                     "A negative value tilts the -X side higher. Set to 0 for no X-axis tilt. "
                     "In belt printer mode, this is automatically synced to the belt angle.");
    def->sidetext = u8"\u00B0";
    def->min = -89;
    def->max = 89;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("build_plate_tilt_y", coFloat);
    def->label = L("Build plate tilt Y");
    def->category = L("Support");
    def->tooltip = L("Tilt angle of the build plate along the Y axis. "
                     "A positive value tilts the plate so the +Y side is higher, shifting gravity toward -Y and increasing overhangs on the +Y side. "
                     "A negative value tilts the -Y side higher. Set to 0 for no Y-axis tilt.");
    def->sidetext = u8"\u00B0";
    def->min = -89;
    def->max = 89;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("belt_printer", coBool);
    def->label = L("Enable belt printing");
    def->category = L("Printable space");
    def->tooltip = L("Enable belt printer mode. Belt printers use a conveyor belt as the build surface, "
                     "tilted at an angle (typically 45 degrees). The slicer will rotate the slicing plane "
                     "and transform G-code coordinates for the tilted build surface.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("belt_printer_infinite_y", coBool);
    def->label = L("Infinite Y axis");
    def->category = L("Printable space");
    def->tooltip = L("Lets parts run past the end of the bed along the belt, so they can be longer than the bed. "
                     "The edge where printing starts and the bed width are still checked.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    // Mesh rotation applied before slicing — the sole mesh-side belt transform AND
    // the single source of truth for the physical belt tilt (bed rendering, support
    // gravity tilt and bed-exclusion projection all derive their angle from this).
    def = this->add("belt_slice_rotation", coEnum);
    def->label = L("Belt tilt axis");
    def->category = L("Printable space");
    def->tooltip = L("Axis the mesh is rotated about before slicing. This is the belt "
                     "printer's tilt: an isometric (no distortion) rotation that also "
                     "drives bed rendering and support gravity tilt, and that the G-code "
                     "back-transform inverts before the machine-frame shear/scale and remap. "
                     "X is the typical gantry tilt (belt travels along Y).");
    def->enum_keys_map = &ConfigOptionEnum<BeltRotationAxis>::get_enum_values();
    def->enum_values  = {"none", "x", "y", "z"};
    def->enum_labels  = {L("None"), L("X"), L("Y"), L("Z")};
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnum<BeltRotationAxis>(BeltRotationAxis::X));

    def = this->add("belt_slice_rotation_angle", coFloat);
    def->label = L("Belt tilt angle");
    def->category = L("Printable space");
    def->tooltip = L("Tilt angle of the belt surface, in degrees. Most belt printers use "
                     "45°. Positive values rotate counter-clockwise looking down the "
                     "positive tilt axis; the magnitude is also the physical belt tilt "
                     "used for bed rendering and support gravity.");
    def->sidetext = L("°");
    def->min = -180.;
    def->max = 180.;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45.));

    def = this->add("belt_frame_tilt_decouple", coBool);
    def->label = L("Decouple machine-frame tilt");
    def->category = L("Printable space");
    def->tooltip = L("Expert override: set the machine-frame (G-code shear/scale) tilt angle "
                     "independently of the pre-slice rotation angle. When disabled, the "
                     "machine-frame transform is derived from the belt tilt angle, so a single "
                     "angle drives both stages. Enable only to compensate for a machine whose "
                     "physical gantry tilt differs from the slicing rotation.");
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("belt_frame_tilt_angle", coFloat);
    def->label = L("Machine-frame tilt angle");
    def->category = L("Printable space");
    def->tooltip = L("Tilt angle (degrees) used to derive the machine-frame shear (cot) and "
                     "scale (1/|sin|) applied to G-code. Only used when 'Decouple machine-frame "
                     "tilt' is enabled; otherwise the belt tilt angle is used.");
    def->sidetext = L("°");
    def->min = -89.9;
    def->max = 89.9;
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionFloat(45.));

    // G-code axis remap with sign. Each field is its own row in the settings tab.  The
    // labels and tooltips are literals in L() so they are extracted for translation.
    auto add_belt_remap = [this](const char *key, const std::string &label, const std::string &tooltip,
                                  RemapAxis default_axis, ConfigOptionMode mode) {
        auto def = this->add(key, coEnum);
        def->label = label;
        def->category = L("Printable space");
        def->tooltip = tooltip;
        def->enum_keys_map = &ConfigOptionEnum<RemapAxis>::get_enum_values();
        def->enum_values  = {"pos_x", "pos_y", "pos_z", "neg_x", "neg_y", "neg_z", "rev_x", "rev_y", "rev_z"};
        def->enum_labels  = {L("+X"), L("+Y"), L("+Z"), L("-X"), L("-Y"), L("-Z"), L("Rev X"), L("Rev Y"), L("Rev Z")};
        def->mode = mode;  // Visibility may also be gated by toggle_line in Tab.cpp
        def->set_default_value(new ConfigOptionEnum<RemapAxis>(default_axis));
    };
    add_belt_remap("gcode_remap_x", L("G-code remap X"),
                   L("Which slicing axis maps to machine X in G-code output. Applied AFTER slicing, during G-code generation."),
                   RemapAxis::PosX, comDevelop);
    add_belt_remap("gcode_remap_y", L("G-code remap Y"),
                   L("Which slicing axis maps to machine Y in G-code output. Applied AFTER slicing, during G-code generation."),
                   RemapAxis::PosY, comDevelop);
    add_belt_remap("gcode_remap_z", L("G-code remap Z"),
                   L("Which slicing axis maps to machine Z in G-code output. Applied AFTER slicing, during G-code generation."),
                   RemapAxis::PosZ, comDevelop);

    // The machine-frame G-code transform (shear + scale) is no longer configured
    // by per-axis keys: it is derived from the belt tilt (belt_slice_rotation axis
    // + angle, or belt_frame_tilt_angle when decoupled) in MachineFrameTransform.

    // Belt support floor debug controls
    def = this->add("belt_support_floor_offset", coFloat);
    def->label = L("Support Floor Z offset");
    def->category = L("Printable space");
    def->tooltip = L("Shifts the computed belt floor up or down (mm). Negative values lower the floor, allowing more supports to survive. Use this to diagnose belt floor formula issues.");
    def->sidetext = L("mm");
    def->min = -500;
    def->max = 500;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("enable_belt_purge_tower", coBool);
    def->label = L("Enable belt purge tower");
    def->category = L("Multimaterial");
    def->tooltip = L("Belt-printer replacement for the wipe/prime tower. When enabled on a belt "
                     "printer, a purge prism is automatically generated next to the printed parts "
                     "and filament-change purging is routed into it (the classic wipe tower cannot "
                     "be used on belt printers because its G-code bypasses the belt transform). "
                     "Only available on belt printers.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("belt_purge_tower_width", coFloat);
    def->label = L("Belt purge tower width");
    def->category = L("Printable space");
    def->tooltip = L("Width (machine X, across the belt) of the purge prism that is automatically "
                     "generated on belt printers when the belt purge tower is enabled and multiple "
                     "filaments are used. Filament-change purging is routed into this prism's "
                     "extrusions instead of a classic wipe tower. Its height is computed "
                     "automatically from the worst-case purge volume per layer: a wider prism "
                     "results in a shorter one.");
    def->sidetext = L("mm");
    def->min = 1.;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(35.));

    def = this->add("tree_support_branch_angle", coFloat);
    def->label = L("Tree support branch angle");
    def->category = L("Support");
    def->tooltip = L("This setting determines the maximum overhang angle that the branches of tree support are allowed to make. "
                     "If the angle is increased, the branches can be printed more horizontally, allowing them to reach farther.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 60;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40.));

    def = this->add("tree_support_branch_angle_organic", coFloat);
    def->label = L("Tree support branch angle");
    def->category = L("Support");
    def->tooltip = L("This setting determines the maximum overhang angle that the branches of tree support are allowed to make. "
                     "If the angle is increased, the branches can be printed more horizontally, allowing them to reach farther.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 60;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(40.));

    def = this->add("tree_support_angle_slow", coFloat);
    def->label = L("Preferred Branch Angle");
    def->category = L("Support");
    // TRN PrintSettings: "Organic supports" > "Preferred Branch Angle"
    def->tooltip = L("The preferred angle of the branches, when they do not have to avoid the model. "
                     "Use a lower angle to make them more vertical and more stable. Use a higher angle for branches to merge faster.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 10;
    def->max = 85;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(25));

    def           = this->add("tree_support_branch_distance", coFloat);
    def->label    = L("Tree support branch distance");
    def->category = L("Support");
    def->tooltip  = L("This setting determines the distance between neighboring tree support nodes.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 1.0;
    def->max      = 10;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.));

    def           = this->add("tree_support_branch_distance_organic", coFloat);
    def->label    = L("Tree support branch distance");
    def->category = L("Support");
    def->tooltip  = L("This setting determines the distance between neighboring tree support nodes.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 1.0;
    def->max      = 10;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("tree_support_top_rate", coPercent);
    def->label = L("Branch Density");
    def->category = L("Support");
    // TRN PrintSettings: "Organic supports" > "Branch Density"
    def->tooltip = L("Adjusts the density of the support structure used to generate the tips of the branches. "
                     "A higher value results in better overhangs but the supports are harder to remove, "
                     "thus it is recommended to enable top support interfaces instead of a high branch density value "
                     "if dense interfaces are needed.");
    def->sidetext = "%";
    def->min = 5;
    def->max_literal = 35;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(30));
    
    def = this->add("tree_support_auto_brim", coBool);
    def->label = L("Auto brim width");
    def->category = L("Quality");
    def->tooltip = L("Enabling this option means the width of the brim for tree support will be automatically calculated.");
    def->set_default_value(new ConfigOptionBool(1));
    
    def = this->add("tree_support_brim_width", coFloat);
    def->label = L("Tree support brim width");
    def->category = L("Quality");
    def->min      = 0.0;
    def->tooltip = L("Distance from tree branch to the outermost brim line.");
    def->set_default_value(new ConfigOptionFloat(3));

    def = this->add("tree_support_tip_diameter", coFloat);
    def->label = L("Tip Diameter");
    def->category = L("Support");
    // TRN PrintSettings: "Organic supports" > "Tip Diameter"
    def->tooltip = L("Branch tip diameter for organic supports.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0.1f;
    def->max = 100.f;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.8));

    def           = this->add("tree_support_branch_diameter", coFloat);
    def->label    = L("Tree support branch diameter");
    def->category = L("Support");
    def->tooltip  = L("This setting determines the initial diameter of support nodes.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 1.0;
    def->max      = 10;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.));

    def = this->add("tree_support_branch_diameter_angle", coFloat);
    // TRN PrintSettings: #lmFIXME 
    def->label = L("Branch Diameter Angle");
    def->category = L("Support");
    // TRN PrintSettings: "Organic supports" > "Branch Diameter Angle"
    def->tooltip = L("The angle of the branches' diameter as they gradually become thicker towards the bottom. "
                     "An angle of 0 will cause the branches to have uniform thickness over their length. "
                     "A bit of an angle can increase stability of the organic support.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->min = 0;
    def->max = 15;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5));

    def           = this->add("tree_support_branch_diameter_organic", coFloat);
    def->label    = L("Tree support branch diameter");
    def->category = L("Support");
    def->tooltip  = L("This setting determines the initial diameter of support nodes.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min      = 1.0;
    def->max      = 10;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.));

    def = this->add("tree_support_wall_count", coInt);
    def->label = L("Support wall loops");
    def->category = L("Support");
    def->tooltip = L("This setting specifies the count of support walls. 0 means auto.");
    def->min = 0;
    def->max = 2;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("tree_support_with_infill", coBool);
    def->label = L("Tree support with infill");
    def->category = L("Support");
    def->tooltip = L("This setting specifies whether to add infill inside large hollows of tree support.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));
    
    def = this->add("support_ironing", coBool);
    def->label = L("Ironing Support Interface");
    def->category = L("Support");
    def->tooltip = L("Ironing is using small flow to print on same height of support interface again to make it more smooth. "
                     "This setting controls whether support interface being ironed. When enabled, support interface will be extruded as solid too.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def                = this->add("support_ironing_pattern", coEnum);
    def->label         = L("Support Ironing Pattern");
    def->tooltip       = L("The pattern that will be used when ironing.");
    def->category      = L("Support");
    def->enum_keys_map = &ConfigOptionEnum<InfillPattern>::get_enum_values();
    def->enum_values.push_back("rectilinear");
    def->enum_values.push_back("concentric");
    def->enum_labels.push_back(L("Rectilinear"));
    def->enum_labels.push_back(L("Concentric"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<InfillPattern>(ipRectilinear));
    
    def = this->add("support_ironing_flow", coPercent);
    def->label = L("Support Ironing flow");
    def->category = L("Support");
    def->tooltip = L("The amount of material to extrude during ironing. Relative to flow of normal support interface layer height. "
                     "Too high value results in overextrusion on the surface.");
    def->sidetext = "%";
    def->ratio_over = "layer_height";
    def->min = 0;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(10));

    def = this->add("support_ironing_spacing", coFloat);
    def->label = L("Support Ironing line spacing");
    def->category = L("Support");
    def->tooltip = L("This is the distance between the lines used for ironing.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.1));

    def = this->add("activate_chamber_temp_control",coBools);
    def->label = L("Activate temperature control");
    def->tooltip = L("Enable this option for automated chamber temperature control. "
                     "This option activates the emitting of an M191 command before the \"machine_start_gcode\" which sets the chamber temperature and waits until it is reached. "
                     "In addition, it emits an M141 command at the end of the print to turn off the chamber heater, if present.\n\n"
                     "This option relies on the firmware supporting the M191 and M141 commands either via macros or natively and is usually used when an active chamber heater is installed.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBools{false});

    def = this->add("chamber_temperature", coInts);
    def->label = L("Chamber temperature");
    def->tooltip = L("For high-temperature materials like ABS, ASA, PC, and PA, a higher chamber temperature can help "
                     "suppress or reduce warping and potentially lead to higher interlayer bonding strength. "
                     "However, at the same time, a higher chamber temperature will reduce the efficiency of air "
                     "filtration for ABS and ASA.\n\n"
                     "For PLA, PETG, TPU, PVA, and other low-temperature materials, this option should be disabled "
                     "(set to 0) as the chamber temperature should be low to avoid extruder clogging caused by "
                     "material softening at the heat break.\n\n"
                     "If enabled, this parameter also sets a G-code variable named chamber_temperature, which can be "
                     "used to pass the desired chamber temperature to your print start macro, or a heat soak macro "
                     "like this:\nPRINT_START (other variables) CHAMBER_TEMP=[chamber_temperature]\n"
                     "This may be useful if your printer does not support M141/M191 commands, or if you desire "
                     "to handle heat soaking in the print start macro if no active chamber heater is installed."
                    );
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Chamber temperature");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("chamber_minimal_temperature", coInts);
    def->label = L("Minimal");
    def->tooltip = L("This is the chamber temperature at which printing should start, while the chamber continues heating "
                     "toward the \"Target\" chamber temperature. For example, set the Target to 60 and the Minimal to 50 to "
                     "begin printing once the chamber reaches 50℃, without waiting for the full 60℃.\n\n"
                     "It sets a G-code variable named chamber_minimal_temperature, which can be passed to your print start macro "
                     "or a heat soak macro, like this:\nPRINT_START (other variables) CHAMBER_MIN_TEMP=[chamber_minimal_temperature]\n\n"
                     "Unlike the \"Target\" chamber temperature, this option does not emit any M141/M191 commands; it only exposes "
                     "the value to your custom G-code. It should not exceed the \"Target\" chamber temperature.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Chamber minimal temperature");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("nozzle_temperature", coInts);
    def->label = L("Other layers");
    def->tooltip = L("Nozzle temperature after the first layer");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->full_label = L("Nozzle temperature");
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts { 200 });

    def = this->add("nozzle_temperature_range_low", coInts);
    def->label = L("Min");
    //def->tooltip = L("");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts { 190 });

    def = this->add("nozzle_temperature_range_high", coInts);
    def->label = L("Max");
    //def->tooltip = L("");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts { 240 });

    def = this->add("head_wrap_detect_zone", coPoints);
    def->label = "Head wrap detect zone"; //do not need translation
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionPoints{});

    def = this->add("detect_thin_wall", coBool);
    def->label = L("Detect thin walls");
    def->category = L("Strength");
    def->tooltip = L("This detects thin walls which can\u2019t contain two lines and uses a single line to print. It may not print as well because it\u2019s not a closed loop.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("change_filament_gcode", coString);
    def->label = L("Change filament G-code");
    def->tooltip = L("This G-code is inserted when filament is changed, including T commands to trigger tool change.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("change_extrusion_role_gcode", coString);
    def->label = L("Change extrusion role G-code");
    def->tooltip = L("This G-code is inserted when the extrusion role is changed.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionString());

    def = this->add("filament_change_extrusion_role_gcode", coStrings);
    def->label = L("Change extrusion role G-code (filament)");
    def->tooltip = L("This G-code is inserted when the extrusion role is changed for the active filament.");
    def->multiline = true;
    def->full_width = true;
    def->height = 5;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionStrings{ "" });

    def = this->add("top_surface_line_width", coFloatOrPercent);
    def->label = L("Top surface");
    def->category = L("Quality");
    def->tooltip = L("Line width for top surfaces. If expressed as a %, it will be computed over the nozzle diameter.");
    def->sidetext = L("mm or %");
    def->ratio_over = "nozzle_diameter";
    def->min = 0;
    def->max = 1000;
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0., false));

    def = this->add("top_surface_speed", coFloats);
    def->label = L("Top surface");
    def->category = L("Speed");
    def->tooltip = L("This is the speed for solid top surface infill.\n\nThe resulting speed is limited by the filament's \"Max volumetric speed\" and, unless the surface is ironed, \"Max external volumetric speed\".");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{100});

    def = this->add("top_shell_layers", coInt);
    def->label = L("Top shell layers");
    def->category = L("Strength");
    def->sidetext = L("layers"); // ORCA add side text
    def->tooltip = L("This is the number of solid layers of top shell, including the top surface layer. When the thickness calculated by this value is thinner than the top shell thickness, the top shell layers will be increased");
    def->full_label = L("Top solid layers");
    def->min = 0;
    def->set_default_value(new ConfigOptionInt(4));

    def = this->add("top_shell_thickness", coFloat);
    def->label = L("Top shell thickness");
    def->category = L("Strength");
    def->tooltip = L("The number of top solid layers is increased when slicing if the thickness calculated by top shell layers is thinner than this value. This can avoid having too thin a shell when layer height is small. 0 means that this setting is disabled and thickness of top shell is determined simply by the number of top shell layers.");
    def->full_label = L("Top shell thickness");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.6));

    def = this->add("top_color_penetration_layers", coInt);
    def->label = L("Top paint penetration layers");
    def->category = L("Strength");
    def->sidetext = L("layers");
    def->tooltip = L("The number of layers, including the top surface layer, that take the color painted on a top surface. "
                     "Set to 0 to use the top shell layers. A value larger than the top shell also colors the sparse "
                     "infill below the painted area.");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def           = this->add("separated_infills", coBool);
    def->label    = L("Separated infills");
    def->category = L("Strength");
    def->tooltip  = L("Centers the internal infill of each part on itself, as if it were sliced on its own, instead of on the "
                       "whole assembly. Parts that touch or overlap are treated as one body and share a center; separate parts "
                       "(or distinct 3D objects) each get their own.\n"
                       "Useful when an assembly groups several objects that should each keep a consistent, self-centered infill.\n"
                       "Adaptive Cubic and Support Cubic always center each part on itself, and Lightning infill is generated for "
                       "the whole object and is unaffected.");
    def->mode     = comExpert;
    def->set_default_value(new ConfigOptionBool(false));

    def                = this->add("center_of_surface_pattern", coEnum);
    def->label         = L("Center surface pattern on");
    def->category      = L("Strength");
    def->tooltip       = L("Chooses where the centering point of centered top/bottom surface patterns (Archimedean Chords, "
                                 "Octagram Spiral) is placed.\n"
                                 " - Each Surface: centers the pattern on every individual surface region, so each island is symmetric on its own.\n"
                                 " - Each Model: centers the pattern on each connected body. Parts that touch or overlap share one center; "
                                 "parts detached from the rest each get their own.\n"
                                 " - Each Assembly: uses a single shared center for the whole object or assembly.");
    def->enum_keys_map = &ConfigOptionEnum<CenterOfSurfacePattern>::get_enum_values();
    def->enum_values.push_back("each_surface");
    def->enum_values.push_back("each_model");
    def->enum_values.push_back("each_assembly");
    def->enum_labels.push_back(L("Each Surface"));
    def->enum_labels.push_back(L("Each Model"));
    def->enum_labels.push_back(L("Each Assembly"));
    def->mode = comExpert;
    def->set_default_value(new ConfigOptionEnum<CenterOfSurfacePattern>(CenterOfSurfacePattern::Each_Surface));

    def = this->add("travel_speed", coFloats);
    def->label = L("Travel");
    def->tooltip = L("This is the speed at which traveling is done.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 1;
    def->mode = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{120});

    def = this->add("travel_speed_z", coFloats);
    //def->label = L("Z travel");
    //def->tooltip = L("Speed of vertical travel along z axis. "
    //                 "This is typically lower because build plate or gantry is hard to be moved. "
    //                 "Zero means using travel speed directly in G-code, but will be limited by printer's ability when run G-code.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->min = 0;
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0.});

    def = this->add("wipe", coBools);
    def->label = L("Wipe while retracting");
    def->tooltip = L("This moves the nozzle along the last extrusion path when retracting to clean any leaked material on the nozzle. This can minimize blobs when printing a new part after traveling.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBools { false });

    def = this->add("wipe_distance", coFloats);
    def->label = L("Wipe distance");
    def->tooltip = L("Describe how long the nozzle will move along the last path when retracting.\n\n"
                     "Depending on how long the wipe operation lasts, how fast and long the extruder/filament retraction settings are, "
                     "a retraction move may be needed to retract the remaining filament.\n\n"
                     "Setting a value in the retract amount before wipe setting below will perform any excess retraction before the wipe, else it will be performed after.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats { 1. });

    def = this->add("enable_mixed_color_sublayer", coBool);
    def->label = L("Mixed color sublayer");
    def->tooltip = L("Enable mixed color sublayer splitting. When enabled, layers containing mixed color "
                     "filaments will be split into sub-layers to achieve color mixing effects.");
    def->category = L("Multimaterial");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("enable_prime_tower", coBool);
    def->label = L("Enable");
    def->tooltip = L("The wiping tower can be used to clean up residue on the nozzle and stabilize the chamber pressure inside the nozzle in order to avoid appearance defects when printing objects.");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("prime_tower_enable_framework", coBool);
    def->label = L("Internal ribs");
    def->tooltip = L("Enable internal ribs to increase the stability of the prime tower.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("flush_volumes_vector", coFloats);
    // BBS: remove _L()
    def->label = ("Purging volumes - load/unload volumes");
    //def->tooltip = L("This vector saves required volumes to change from/to each tool used on the "
    //                 "wipe tower. These values are used to simplify creation of the full purging "
    //                 "volumes below.");

    // BBS: change 70.f => 140.f
    def->set_default_value(new ConfigOptionFloats { 140.f, 140.f, 140.f, 140.f, 140.f, 140.f, 140.f, 140.f });

    def = this->add("flush_volumes_matrix", coFloats);
    def->label = L("Purging volumes");
    //def->tooltip = L("This matrix describes volumes (in cubic millimeters) required to purge the"
    //                 " new filament on the wipe tower for any given pair of tools.");
    // BBS: change 140.f => 280.f
    def->set_default_value(new ConfigOptionFloats {   0.f, 280.f, 280.f, 280.f,
                                                    280.f,   0.f, 280.f, 280.f,
                                                    280.f, 280.f,   0.f, 280.f,
                                                    280.f, 280.f, 280.f,   0.f });

    def = this->add("flush_multiplier", coFloats);
    def->label = L("Flush multiplier");
    def->tooltip = L("The actual flushing volumes is equal to the flush multiplier value multiplied by the flushing volumes in the table.");
    //def->sidetext = "";
    def->set_default_value(new ConfigOptionFloats{0.3});

    // Fast-purge mode: the flush multiplier used when prime_volume_mode==Fast.
    // Only consumed on the pvmFast branch (default prime_volume_mode==Default reads flush_multiplier),
    // so this key is inert for the shipping fleet. Kept out of the g-code config block (banned_keys).
    def = this->add("flush_multiplier_fast", coFloats);
    def->label = L("Flush multiplier (Fast mode)");
    def->tooltip = L("The flush multiplier used in fast purge mode.");
    def->set_default_value(new ConfigOptionFloats{1.2});

    // Orca: used by the generic (Type2) wipe tower; also the fallback for filament_prime_volume on Type1.
    def = this->add("prime_volume", coFloat);
    def->label = L("Prime volume");
    def->tooltip = L("This is the volume of material to prime the extruder with on the tower.");
    def->sidetext = L(u8"mm³");	// cubic millimeters, CIS languages need translation
    def->min = 1.0;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(45.));

    // Dual-extruder purge control: Default reproduces current behaviour
    // (per-extruder flush_multiplier + filament_prime_volume); Saving reduces the prime volume,
    // Fast selects flush_multiplier_fast + filament_flush_temp_fast. Default pvmDefault = inert.
    def = this->add("prime_volume_mode", coEnum);
    def->label = L("Prime volume mode");
    def->tooltip = L("Selects how the wipe-tower prime and flush volumes are computed on multi-extruder printers.");
    def->enum_keys_map = &ConfigOptionEnum<PrimeVolumeMode>::get_enum_values();
    def->enum_values.push_back("Default");
    def->enum_values.push_back("Saving");
    def->enum_values.push_back("Fast");
    def->enum_labels.push_back(L("Default"));
    def->enum_labels.push_back(L("Saving"));
    def->enum_labels.push_back(L("Fast"));
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionEnum<PrimeVolumeMode>(pvmDefault));

    def = this->add("wipe_tower_x", coFloats);
    //def->label = L("Position X");
    //def->tooltip = L("X coordinate of the left front corner of a wipe tower.");
    //def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comDevelop;
    // BBS: change data type to floats to add partplate logic
    def->set_default_value(new ConfigOptionFloats{ 15. });

    def = this->add("wipe_tower_y", coFloats);
    //def->label = L("Position Y");
    //def->tooltip = L("Y coordinate of the left front corner of a wipe tower.");
    //def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comDevelop;
    // BBS: change data type to floats to add partplate logic
    def->set_default_value(new ConfigOptionFloats{ 220. });

    def = this->add("prime_tower_width", coFloat);
    def->label = L("Width");
    def->tooltip = L("This is the width of prime towers.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 2.0;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(60.));

    def = this->add("wipe_tower_rotation_angle", coFloat);
    def->label = L("Wipe tower rotation angle");
    def->tooltip = L("Wipe tower rotation angle with respect to X axis.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("prime_tower_brim_width", coFloat);
    def->gui_type = ConfigOptionDef::GUIType::f_enum_open;
    def->label = L("Brim width");
    def->tooltip = L("Brim width of prime tower, negative number means auto calculated width based on the height of prime tower.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->min = -1;
    def->enum_values.push_back("-1");
    def->enum_labels.push_back(L("Auto"));
    def->set_default_value(new ConfigOptionFloat(3.));

    def = this->add("wipe_tower_cone_angle", coFloat);
    def->label = L("Stabilization cone apex angle");
    def->tooltip = L("Angle at the apex of the cone that is used to stabilize the wipe tower. "
                     "Larger angle means wider base.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode = comAdvanced;
    def->min = 0.;
    def->max = 90.;
    def->set_default_value(new ConfigOptionFloat(30.0));
    
    // Options of Bambu Studio's prime tower, read by the multi-diameter tower only.
    // Orca: off by default, as the P3C filament presets of Bambu Studio set it.
    def          = this->add("filament_idle_travel_cooling_enabled", coBools);
    def->label   = L("Idle travel cooling");
    def->tooltip = L("When filament change length is zero, perform idle travel cooling to help the nozzle cool down. Disabling this will turn off the heater directly without idle travel, which saves print time but may cause stringing for some materials.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBools{false});

    def           = this->add("prime_tower_tail_speed_factor", coPercent);
    def->label    = L("Tail speed factor");
    def->tooltip  = L("Scale the printing speed of the last section printed each time before the toolhead leaves the prime tower (the length is set by the tail slowdown volume) relative to the tower printing speed. That trailing section may be the outer wall, a tool-change wipe or infill, whichever comes last. Lower values slow it down to soften the flow change when moving back to the model. Does not affect the first layer.");
    def->sidetext = L("%");
    def->mode     = comAdvanced;
    def->min      = 10;
    def->max      = 100;
    def->set_default_value(new ConfigOptionPercent(100));

    def           = this->add("prime_tower_tail_slowdown_volume", coFloat);
    def->label    = L("Tail slowdown volume");
    def->tooltip  = L("Only the final part printed each time before the toolhead leaves the prime tower, measured as this extruded volume, is slowed down by the tail speed factor; the rest keeps the normal tower speed. That trailing part may be the outer wall, a tool-change wipe or infill. Set to 0 to slow down the whole tower path of each visit. Does not affect the first layer.");
    def->sidetext = L("mm³");
    def->mode     = comAdvanced;
    def->min      = 0;
    def->set_default_value(new ConfigOptionFloat(10));

    def           = this->add("prime_tower_acceleration", coFloat);
    def->label    = L("Acceleration");
    def->tooltip  = L("The acceleration used for prime tower extrusions. Does not affect the first layer. 0 means using the global default acceleration.");
    def->sidetext = L("mm/s²");
    def->mode     = comDevelop;
    def->min      = 0;
    def->set_default_value(new ConfigOptionFloat(0.));

    def          = this->add("prime_tower_side_scrape", coBool);
    def->label   = L("Side scrape after tool change");
    def->tooltip = L("After a tool change and before the wipe line, move the nozzle to the prime tower side wall and "
                     "do a diagonal lift scrape (travel only, no extrusion). This scrapes the oozed filament stub onto "
                     "the side wall instead of letting it pile up on the prime tower top surface.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def                = this->add("prime_tower_side_scrape_face", coEnum);
    def->label         = L("Side scrape walls");
    def->tooltip       = L("Which pair of opposite prime tower walls the diagonal scrape runs on. "
                           "Note that enabling the side scrape always disables depth shrinkage of the prime "
                           "tower (the outer wall stays at the full depth on every layer), regardless of this "
                           "setting, so that the scrape can descend safely outside the walls.");
    def->enum_keys_map = &ConfigOptionEnum<SideScrapeFace>::get_enum_values();
    def->enum_values.emplace_back("left_right");
    def->enum_values.emplace_back("front_back");
    def->enum_labels.emplace_back(L("Left and right"));
    def->enum_labels.emplace_back(L("Front and back"));
    def->mode          = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SideScrapeFace>(sssfFrontBack));

    def           = this->add("prime_tower_side_scrape_length", coFloat);
    def->label    = L("Side scrape length");
    def->tooltip  = L("Horizontal distance the nozzle travels inward from the prime tower side wall during the diagonal scrape.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.1;
    def->max      = 20;
    def->set_default_value(new ConfigOptionFloat(2.));

    def           = this->add("prime_tower_side_scrape_height", coFloat);
    def->label    = L("Side scrape lift height");
    def->tooltip  = L("How far the nozzle descends below the current wipe-tower top before the "
                      "diagonal scrape. The actual descent is clamped so the nozzle stays above the "
                      "wipe tower's brim and first layer (avoids hitting the brim or the bed when the "
                      "tower is still short). Layers with no room left for a descent get no scrape.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.1;
    def->max      = 10;
    def->set_default_value(new ConfigOptionFloat(1.5));

    def           = this->add("prime_tower_side_scrape_speed", coFloat);
    def->label    = L("Side scrape speed");
    def->tooltip  = L("Movement speed of the diagonal side scrape.");
    def->sidetext = L("mm/s");
    def->mode     = comAdvanced;
    def->min      = 1;
    def->max      = 2000;
    def->set_default_value(new ConfigOptionFloat(1400.));

    def           = this->add("prime_tower_side_scrape_wall_gap", coFloat);
    def->label    = L("Side scrape wall gap");
    def->tooltip  = L("Distance kept between the diagonal side scrape line and the prime tower outer wall. "
                      "A positive value keeps the scrape outside the wall; the outer wall position is taken as "
                      "the outermost of the current and previous layer walls at the scrape location so the "
                      "scrape never cuts into the tower.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = -2;
    def->max      = 10;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def           = this->add("prime_tower_side_scrape_point_spacing", coFloat);
    def->label    = L("Side scrape point spacing");
    def->tooltip  = L("Target distance between consecutive side scrape start points along one side wall. "
                      "Scrape starts are spread over both side walls so the ooze stubs do not pile up at a "
                      "single spot. The number of points is derived from this spacing and the length of the "
                      "straight part of the side wall, so the effective spacing can be smaller than requested "
                      "when the straight part is short.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.5;
    def->max      = 50;
    def->set_default_value(new ConfigOptionFloat(1.));

    def           = this->add("prime_tower_side_scrape_along_length", coFloat);
    def->label    = L("Side scrape along-wall length");
    def->tooltip  = L("Upper bound for the empty travel along the side wall performed right after the diagonal "
                      "scrape, before the nozzle moves to the wipe line start. It smears the ooze stub further "
                      "along the wall. The travel never leaves the straight part of the side wall, so the actual "
                      "length is only the room left between the scrape start and the end of that straight part. "
                      "On a rib prime tower the straight part can be just a few millimetres, in which case the "
                      "travel is much shorter than the value set here.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0;
    def->max      = 50;
    def->set_default_value(new ConfigOptionFloat(2.));

    def = this->add("wipe_tower_max_purge_speed", coFloat);
    def->label = L("Maximum wipe tower print speed");
    def->tooltip = L("The maximum print speed when purging in the wipe tower and printing the wipe tower sparse layers. "
                     "When purging, if the sparse infill speed or calculated speed from the filament max volumetric speed is lower, the lowest will be used instead.\n\n"
                     "When printing the sparse layers, if the sparse infill speed or calculated speed from the filament max volumetric speed is lower, the lowest will be used instead.\n\n"
                     "Increasing this speed may affect the tower's stability as well as increase the force with which the nozzle collides with any blobs that may have formed on the wipe tower.\n\n"
                     "Before increasing this parameter beyond the default of 90 mm/s, make sure your printer can reliably bridge at the increased speeds and that ooze when tool changing is well controlled.\n\n"
                     "For the wipe tower external perimeters the internal perimeter speed is used, also limited by this setting.");
    def->sidetext = L("mm/s");	// millimeters per second, CIS languages need translation
    def->mode = comAdvanced;
    def->min = 10;
    def->set_default_value(new ConfigOptionFloat(90.));

    def = this->add("wipe_tower_wall_type", coEnum);
    def->label = L("Wall type");
    def->tooltip = L("Wipe tower outer wall type.\n"
                    "1. Rectangle: A rectangle with fixed width and height.\n"
                    "2. Cone: A cone with a fillet at the bottom to help stabilize the wipe tower.\n"
                    "3. Rib: The default wall type, which adds four ribs to the tower wall for enhanced stability.");
    def->enum_keys_map = &ConfigOptionEnum<WipeTowerWallType>::get_enum_values();
    def->enum_values.emplace_back("rectangle");
    def->enum_values.emplace_back("cone");
    def->enum_values.emplace_back("rib");
    def->enum_labels.emplace_back(L("Rectangle"));
    def->enum_labels.emplace_back(L("Cone"));
    def->enum_labels.emplace_back(L("Rib"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<WipeTowerWallType>(wtwRib));

    def           = this->add("wipe_tower_extra_rib_length", coFloat);
    def->label    = L("Extra rib length");
    def->tooltip  = L("Positive values can increase the size of the rib wall, while negative values can reduce the size. "
                       "However, the size of the rib wall can not be smaller than that determined by the cleaning volume.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->max      = 300;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def           = this->add("wipe_tower_rib_width", coFloat);
    def->label    = L("Rib width");
    def->tooltip  = L("Rib width is always less than half the prime tower side length.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode     = comAdvanced;
    def->min      = 0;
    def->max      = 300;
    def->set_default_value(new ConfigOptionFloat(8));

    def          = this->add("wipe_tower_fillet_wall", coBool);
    def->label   = L("Fillet wall");
    def->tooltip = L("The wall of prime tower will fillet.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));


    def = this->add("wipe_tower_filament", coInt);
    def->gui_type = ConfigOptionDef::GUIType::i_enum_open;
    def->label = L("Prime tower");
    def->category = L("Extruders");
    def->tooltip = L("The extruder to use when printing perimeter of the wipe tower. "
                     "Set to 0 to use the one that is available (non-soluble would be preferred).");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("wiping_volumes_extruders", coFloats);
    def->label = L("Purging volumes - load/unload volumes");
    def->tooltip = L("This vector saves required volumes to change from/to each tool used on the "
                     "wipe tower. These values are used to simplify creation of the full purging "
                     "volumes below.");
    def->set_default_value(new ConfigOptionFloats { 70., 70., 70., 70., 70., 70., 70., 70., 70., 70.  });

    def = this->add("prime_tower_feedrate_factor", coFloat);
    def->label = L("Prime tower feedrate factor");
    def->tooltip = L("Scale the flow-derived speed of prime tower wipes on rack hotend printers.");
    def->mode = comDevelop;
    def->min = 0.01;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("prime_tower_line_width", coFloat);
    def->label = L("Prime tower line width");
    def->tooltip = L("Extrusion line width for the prime tower. Set to 0 to use the automatic width based on the nozzle diameter.");
    def->sidetext = L("mm");
    def->mode = comAdvanced;
    def->min = 0;
    def->max = 5;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("prime_tower_line_ironing", coBool);
    def->label = L("Prime tower line ironing");
    def->tooltip = L("Iron the start of the wipe line on the prime tower.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def          = this->add("prime_tower_skip_points", coBool);
    def->label   = L("Skip points");
    def->tooltip = L("The wall of prime tower will skip the start points of wipe path.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def          = this->add("filament_idle_travel_cooling_enabled", coBools);
    def->label   = L("Idle travel cooling");
    def->tooltip = L("When filament change length is zero, perform idle travel cooling to help the nozzle cool down. Disabling this will turn off the heater directly without idle travel, which saves print time but may cause stringing for some materials.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBools{true});


    def          = this->add("filament_prime_tower_speed_factor_curve", coStrings);
    def->label   = L("Prime tower speed factor curve");
    def->tooltip = L("Controls the speed factor ramp when priming on the wipe tower after a tool change. "
                     "Enter comma-separated multipliers of the target speed, one per wipe line. "
                     "For example: \"0.33,0.375,0.458,0.875,0.875\" means the 1st line runs at 33%, "
                     "the 2nd at 37.5%, and so on. If fewer than 5 values are given, the last value "
                     "is reused for remaining lines. Each value is clamped to 0.01 ~ 5.0. "
                     "Leave empty to use the built-in default curve (0.33, 0.375, 0.458, 0.875, 0.875).");
    def->mode    = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});


    def           = this->add("prime_tower_acceleration", coFloat);
    def->label    = L("Acceleration");
    def->tooltip  = L("The acceleration used for prime tower extrusions. Does not affect the first layer. 0 means using the global default acceleration.");
    def->sidetext = L("mm/s²");
    def->mode     = comDevelop;
    def->min      = 0;
    def->set_default_value(new ConfigOptionFloat(0.));

    def           = this->add("prime_tower_feedrate_factor", coFloat);
    def->label    = L("Prime tower feedrate factor");
    def->tooltip  = L("Feedrate scaling factor for prime/wipe tower extrusion when hotends are handled as extruders. "
                      "It does not affect all tower travel moves. 1.0 means no change; values below 1.0 slow down, above 1.0 speed up.");
    def->mode     = comAdvanced;
    def->min      = 0.01;
    def->set_default_value(new ConfigOptionFloat(1.));


    def           = this->add("prime_tower_ironing_speed", coFloat);
    def->label    = L("Ironing speed");
    def->tooltip  = L("Speed of prime tower ironing movements");
    def->sidetext = L("mm/s");
    def->mode     = comAdvanced;
    def->min      = 1;
    def->max      = 100;
    def->set_default_value(new ConfigOptionFloat(10.));


    def          = this->add("prime_tower_line_ironing", coBool);
    def->label   = L("Line ironing");
    def->tooltip = L("Enable line ironing for prime tower wipe paths");
    def->mode    = comAdvanced;
    // On by default, as Orca's tower always line-ironed before the option existed.
    def->set_default_value(new ConfigOptionBool(true));


    def           = this->add("prime_tower_line_width", coFloat);
    def->label    = L("Line width");
    def->tooltip  = L("Line width for prime tower normal wiping paths. 0 means auto-calculated from nozzle diameter.");
    def->sidetext = L("mm");
    def->mode     = comDevelop;
    def->min      = 0;
    def->max      = 5;
    def->set_default_value(new ConfigOptionFloat(0.));


    def           = this->add("prime_tower_ramming_line_width", coFloat);
    def->label    = L("Ramming line width");
    def->tooltip  = L("Line width for prime tower nozzle-change (ramming) paths. 0 means using the default mapping table.");
    def->sidetext = L("mm");
    def->mode     = comDevelop;
    def->min      = 0;
    def->max      = 5;
    def->set_default_value(new ConfigOptionFloat(0.));


    def          = this->add("prime_tower_side_scrape", coBool);
    def->label   = L("Side scrape after tool change");
    def->tooltip = L("After a tool change and before the wipe line, move the nozzle to the prime tower side wall and "
                     "do a diagonal lift scrape (travel only, no extrusion). This scrapes the oozed filament stub onto "
                     "the side wall instead of letting it pile up on the prime tower top surface.");
    def->mode    = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));


    def           = this->add("prime_tower_side_scrape_along_length", coFloat);
    def->label    = L("Side scrape along-wall length");
    def->tooltip  = L("Upper bound for the empty travel along the side wall performed right after the diagonal "
                      "scrape, before the nozzle moves to the wipe line start. It smears the ooze stub further "
                      "along the wall. The travel never leaves the straight part of the side wall, so the actual "
                      "length is only the room left between the scrape start and the end of that straight part. "
                      "On a rib prime tower the straight part can be just a few millimeters, in which case the "
                      "travel is much shorter than the value set here.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0;
    def->max      = 50;
    def->set_default_value(new ConfigOptionFloat(2.));


    def                = this->add("prime_tower_side_scrape_face", coEnum);
    def->label         = L("Side scrape walls");
    def->tooltip       = L("Which pair of opposite prime tower walls the diagonal scrape runs on. "
                           "Note that enabling the side scrape always disables depth shrinkage of the prime "
                           "tower (the outer wall stays at the full depth on every layer), regardless of this "
                           "setting, so that the scrape can descend safely outside the walls.");
    def->enum_keys_map = &ConfigOptionEnum<SideScrapeFace>::get_enum_values();
    def->enum_values.emplace_back("left_right");
    def->enum_values.emplace_back("front_back");
    def->enum_labels.emplace_back(L("Left and right"));
    def->enum_labels.emplace_back(L("Front and back"));
    def->mode          = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SideScrapeFace>(sssfFrontBack));


    def           = this->add("prime_tower_side_scrape_height", coFloat);
    def->label    = L("Side scrape lift height");
    def->tooltip  = L("How far the nozzle descends below the current wipe-tower top before the "
                      "diagonal scrape. The actual descent is clamped so the nozzle stays above the "
                      "wipe tower's brim and first layer (avoids hitting the brim or the bed when the "
                      "tower is still short). Layers with no room left for a descent get no scrape.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.1;
    def->max      = 10;
    def->set_default_value(new ConfigOptionFloat(1.5));


    def           = this->add("prime_tower_side_scrape_length", coFloat);
    def->label    = L("Side scrape length");
    def->tooltip  = L("Horizontal distance the nozzle travels inward from the prime tower side wall during the diagonal scrape.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.1;
    def->max      = 20;
    def->set_default_value(new ConfigOptionFloat(2.));


    def           = this->add("prime_tower_side_scrape_point_spacing", coFloat);
    def->label    = L("Side scrape point spacing");
    def->tooltip  = L("Target distance between consecutive side scrape start points along one side wall. "
                      "Scrape starts are spread over both side walls so the ooze stubs do not pile up at a "
                      "single spot. The number of points is derived from this spacing and the length of the "
                      "straight part of the side wall, so the effective spacing can be smaller than requested "
                      "when the straight part is short.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = 0.5;
    def->max      = 50;
    def->set_default_value(new ConfigOptionFloat(1.));


    def           = this->add("prime_tower_side_scrape_speed", coFloat);
    def->label    = L("Side scrape speed");
    def->tooltip  = L("Movement speed of the diagonal side scrape.");
    def->sidetext = L("mm/s");
    def->mode     = comAdvanced;
    def->min      = 1;
    def->max      = 2000;
    def->set_default_value(new ConfigOptionFloat(1400.));


    def           = this->add("prime_tower_side_scrape_wall_gap", coFloat);
    def->label    = L("Side scrape wall gap");
    def->tooltip  = L("Distance kept between the diagonal side scrape line and the prime tower outer wall. "
                      "A positive value keeps the scrape outside the wall; the outer wall position is taken as "
                      "the outermost of the current and previous layer walls at the scrape location so the "
                      "scrape never cuts into the tower.");
    def->sidetext = L("mm");
    def->mode     = comAdvanced;
    def->min      = -2;
    def->max      = 10;
    def->set_default_value(new ConfigOptionFloat(0.2));


    def           = this->add("prime_tower_tail_slowdown_volume", coFloat);
    def->label    = L("Tail slowdown volume");
    def->tooltip  = L("Only the final part printed each time before the toolhead leaves the prime tower, measured as this extruded volume, is slowed down by the tail speed factor; the rest keeps the normal tower speed. That trailing part may be the outer wall, a tool-change wipe or infill. Set to 0 to slow down the whole tower path of each visit. Does not affect the first layer.");
    def->sidetext = L("mm³");
    def->mode     = comAdvanced;
    def->min      = 0;
    def->set_default_value(new ConfigOptionFloat(10));


    def           = this->add("prime_tower_tail_speed_factor", coPercent);
    def->label    = L("Tail speed factor");
    def->tooltip  = L("Scale the printing speed of the last section printed each time before the toolhead leaves the prime tower (the length is set by the tail slowdown volume) relative to the tower printing speed. That trailing section may be the outer wall, a tool-change wipe or infill, whichever comes last. Lower values slow it down to soften the flow change when moving back to the model. Does not affect the first layer.");
    def->sidetext = L("%");
    def->mode     = comAdvanced;
    def->min      = 10;
    def->max      = 100;
    def->set_default_value(new ConfigOptionPercent(100));


    def      = this->add("prime_tower_flat_ironing", coBool);
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("enable_tower_interface_features", coBool);
    def->label = L("Enable tower interface features");
    def->tooltip = L("Enable optimized prime tower interface behavior when different materials meet.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("enable_tower_interface_cooldown_during_tower", coBool);
    def->label = L("Cool down from interface boost during prime tower");
    def->tooltip = L("When interface-layer temperature boost is active, set the nozzle back to print temperature at the start of the prime tower so it cools down during the tower.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def           = this->add("prime_tower_infill_gap", coPercent);
    def->label    = L("Infill gap");
    def->tooltip  = L("Infill gap.");
    def->sidetext = "%";
    def->mode     = comAdvanced;
    def->min      = 100;
    def->set_default_value(new ConfigOptionPercent(150));

    def = this->add("flush_into_infill", coBool);
    def->category = L("Flush options");
    def->label = L("Flush into objects' infill");
    def->tooltip = L("Purging after filament change will be done inside objects\' infills. This may lower the amount of waste and decrease the print time. If the walls are printed with transparent filament, the mixed color infill will be visible. It will not take effect unless the prime tower is enabled.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("flush_into_support", coBool);
    def->category = L("Flush options");
    def->label = L("Flush into objects' support");
    def->tooltip = L("Purging after filament change will be done inside objects\' support. This may lower the amount of waste and decrease the print time. It will not take effect unless a prime tower is enabled.");
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("flush_into_objects", coBool);
    def->category = L("Flush options");
    def->label = L("Flush into this object");
    def->tooltip = L("This object will be used to purge the nozzle after a filament change to save filament and decrease the print time. "
        "Colors of the objects will be mixed as a result. "
        "It will not take effect unless the prime tower is enabled.");
    def->set_default_value(new ConfigOptionBool(false));

    // Internal marker (not shown in any settings tab): identifies the auto-generated
    // belt purge prism so it can be updated/removed by the auto-manager and aligned
    // to the object layer grid by the backend. Persisted to 3mf like any per-object key.
    def = this->add("belt_purge_tower_object", coBool);
    def->category = L("Flush options");
    def->label = L("Belt purge tower object");
    def->tooltip = L("Marks the auto-generated belt purge prism. Managed automatically; do not set manually.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("wipe_tower_bridging", coFloat);
    def->label = L("Maximal bridging distance");
    def->tooltip = L("Maximal distance between supports on sparse infill sections.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(10.));

    def = this->add("wipe_tower_extra_spacing", coPercent);
    def->label = L("Wipe tower purge lines spacing");
    def->tooltip = L("Spacing of purge lines on the wipe tower.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 100.;
    def->max = 300.;
    def->set_default_value(new ConfigOptionPercent(100.));

    def = this->add("wipe_tower_extra_flow", coPercent);
    def->label = L("Extra flow for purging");
    def->tooltip = L("Extra flow used for the purging lines on the wipe tower. This makes the purging lines thicker "
                     "than they normally would be. The spacing is adjusted automatically.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 100.;
    def->max = 300.;
    def->set_default_value(new ConfigOptionPercent(100.));

    def = this->add("idle_temperature", coInts);
    def->label = L("Idle temperature");
    def->tooltip = L("Nozzle temperature when the tool is currently not used in multi-tool setups. "
                     "This is only used when 'Ooze prevention' is active in Print Settings. Set to 0 to disable.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min = 0;
    def->max = max_temp;
    def->set_default_value(new ConfigOptionInts{0});

    def = this->add("xy_hole_compensation", coFloat);
    def->label = L("X-Y hole compensation");
    def->category = L("Quality");
    def->tooltip = L("Holes in objects will expand or contract in the XY plane by the set value. Positive values make holes bigger and negative values make holes smaller. This function is used to adjust sizes slightly when objects have assembly issues.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("xy_contour_compensation", coFloat);
    def->label = L("X-Y contour compensation");
    def->category = L("Quality");
    def->tooltip = L("Contours of objects will expand or contract in the XY plane by the set value. Positive values make contours bigger and negative values make contours smaller. This function is used to adjust sizes slightly when objects have assembly issues.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("hole_to_polyhole", coBool);
    def->label = L("Convert holes to polyholes");
    def->category = L("Quality");
    def->tooltip = L("Search for almost-circular holes that span more than one layer and convert the geometry to polyholes."
                     " Use the nozzle size and the (biggest) diameter to compute the polyhole."
                     "\nSee http://hydraraptor.blogspot.com/2011/02/polyholes.html");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("hole_to_polyhole_threshold", coFloatOrPercent);
    def->label = L("Polyhole detection margin");
    def->category = L("Quality");
    // xgettext:no-c-format, no-boost-format
    def->tooltip = L("Maximum defection of a point to the estimated radius of the circle."
                     "\nAs cylinders are often exported as triangles of varying size, points may not be on the circle circumference."
                     " This setting allows you some leeway to broaden the detection."
                     "\nIn mm or in % of the radius.");
    def->sidetext = L("mm or %");
    def->max_literal = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloatOrPercent(0.01, false));

    def = this->add("hole_to_polyhole_twisted", coBool);
    def->label = L("Polyhole twist");
    def->category = L("Quality");
    def->tooltip = L("Rotate the polyhole every layer.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("hole_to_polyhole_max_edges", coInt);
    def->label = L("Maximum Polyhole edge count");
    def->category = L("Quality");
    def->tooltip = L("Maximum number of polyhole edges"
            "\nThis setting limits the amount of edges a polyhole can have");
    def->mode = comExpert;
    def->min = 3;
    def->set_default_value(new ConfigOptionInt(50));

    def = this->add("thumbnails", coString);
    def->label = L("G-code thumbnails");
    def->tooltip = L("Picture sizes to be stored into a .gcode and .sl1 / .sl1s files, in the following format: \"XxY, XxY, ...\"");
    def->mode = comAdvanced;
    def->gui_type = ConfigOptionDef::GUIType::one_string;
    def->set_default_value(new ConfigOptionString("48x48/PNG,300x300/PNG"));

    def = this->add("thumbnails_format", coEnum);
    def->label = L("Format of G-code thumbnails");
    def->tooltip = L("Format of G-code thumbnails: PNG for best quality, JPG for smallest size, QOI for low memory firmware.");
    def->mode = comAdvanced;
    def->enum_keys_map = &ConfigOptionEnum<GCodeThumbnailsFormat>::get_enum_values();
    def->enum_values.push_back("PNG");
    def->enum_values.push_back("JPG");
    def->enum_values.push_back("QOI");
    def->enum_values.push_back("BTT_TFT");
    def->enum_values.push_back("COLPIC");
    def->enum_labels.push_back("PNG");
    def->enum_labels.push_back("JPG");
    def->enum_labels.push_back("QOI");
    def->enum_labels.push_back("BTT TT");
    def->enum_labels.push_back("ColPic");
    def->set_default_value(new ConfigOptionEnum<GCodeThumbnailsFormat>(GCodeThumbnailsFormat::PNG));

    def = this->add("use_relative_e_distances", coBool);
    def->label = L("Use relative E distances");
    def->tooltip = L("Relative extrusion is recommended when using \"label_objects\" option. "
                   "Some extruders work better with this option unchecked (absolute extrusion mode). "
                   "Wipe tower is only compatible with relative mode. It is recommended on "
                   "most printers. Default is checked.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("wall_generator", coEnum);
    def->label = L("Wall generator");
    def->category = L("Quality");
    def->tooltip = L("The classic wall generator produces walls with constant extrusion width and for very thin areas, gap-fill is used. The Arachne engine produces walls with variable extrusion width.");
    def->enum_keys_map = &ConfigOptionEnum<PerimeterGeneratorType>::get_enum_values();
    def->enum_values.push_back("classic");
    def->enum_values.push_back("arachne");
    def->enum_labels.push_back(L("Classic"));
    def->enum_labels.push_back(L("Arachne"));
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<PerimeterGeneratorType>(PerimeterGeneratorType::Arachne));

    def = this->add("wall_transition_length", coPercent);
    def->label = L("Wall transition length");
    def->category = L("Quality");
    def->tooltip = L("When transitioning between different numbers of walls as the part becomes thinner, a certain amount of space is allotted to split or join the wall segments. It\'s expressed as a percentage over nozzle diameter.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionPercent(100));

    def = this->add("wall_transition_filter_deviation", coPercent);
    def->label = L("Wall transitioning filter margin");
    def->category = L("Quality");
    def->tooltip = L("Prevent transitioning back and forth between one extra wall and one less. This "
        "margin extends the range of extrusion widths which follow to [Minimum wall width "
        "- margin, 2 * Minimum wall width + margin].\n\nIncreasing this margin "
        "reduces the number of transitions, which reduces the number of extrusion "
        "starts/stops and travel time. However, large extrusion width variation can lead to "
        "under- or overextrusion problems.\n\n"
        "It's expressed as a percentage over nozzle diameter.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionPercent(25));

    def = this->add("wall_transition_angle", coFloat);
    def->label = L("Wall transitioning threshold angle");
    def->category = L("Quality");
    def->tooltip = L("When to create transitions between even and odd numbers of walls. A wedge shape with"
        " an angle greater than this setting will not have transitions and no walls will be "
        "printed in the center to fill the remaining space. Reducing this setting reduces "
        "the number and length of these center walls, but may leave gaps or overextrude.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->mode = comAdvanced;
    def->min = 1.;
    def->max = 59.;
    def->set_default_value(new ConfigOptionFloat(10.));

    def = this->add("wall_distribution_count", coInt);
    def->label = L("Wall distribution count");
    def->category = L("Quality");
    def->tooltip = L("The number of walls, counted from the center, over which the variation needs to be "
        "spread. Lower values mean that the outer walls don't change in width.");
    def->mode = comAdvanced;
    def->min = 1;
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("min_feature_size", coPercent);
    def->label = L("Minimum feature size");
    def->category = L("Quality");
    def->tooltip = L("Minimum thickness of thin features. Model features that are thinner than this value will not be printed, "
                     "while features thicker than than this value will be widened to the minimum wall width. "
                     "It's expressed as a percentage over nozzle diameter.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionPercent(25));

    def = this->add("min_length_factor", coFloat);
    def->label = L("Minimum wall length");
    def->category = L("Quality");
    def->tooltip = L("Adjust this value to prevent short, unclosed walls from being printed, which could increase print time. "
    "The value is a multiple of the wall width. Higher values remove more and longer walls. "
    "A short wall that is all there is of an island, such as the tip of a spike, is always kept.\n\n"
    "NOTE: Bottom and top surfaces will not be affected by this value to prevent visual gaps on the outside of the model. "
    "Adjust 'One wall threshold' in the 'Walls and surfaces' settings below to adjust the sensitivity of what is considered a top-surface. "
    "'One wall threshold' is only visible if this setting is set above 0.5, or if single-wall top surfaces is enabled.");
    def->mode = comAdvanced;
    def->min = 0.0;
    def->max = 25.0;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("wall_maximum_resolution", coFloat);
    def->label = L("Maximum wall resolution");
    def->category = L("Quality");
    def->tooltip  = L("This value determines the smallest wall line segment length in mm. "
        "The smaller you set this value, the more accurate and precise the walls will be.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comExpert;
    def->min = 0.005;
    def->max = 0.5f;
    def->set_default_value(new ConfigOptionFloat(0.5f));

    def = this->add("wall_maximum_deviation", coFloat);
    def->label = L("Maximum wall deviation");
    def->category = L("Quality");
    def->tooltip = L("The maximum deviation allowed when reducing the resolution for the 'Maximum wall resolution' setting. If you increase this, "
        "the print will be less accurate, but the G-code will be smaller. 'Maximum wall deviation' limits 'Maximum wall resolution', "
        "so if the two conflict, 'Maximum wall deviation' takes precedence.");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->mode = comExpert;
    def->min = 0.005f;
    def->max = 0.05f;
    def->set_default_value(new ConfigOptionFloat(0.025f));

    def = this->add("initial_layer_min_bead_width", coPercent);
    def->label = L("First layer minimum wall width");
    def->category = L("Quality");
    def->tooltip = L("The minimum wall width that should be used for the first layer is recommended to be set "
                     "to the same size as the nozzle. This adjustment is expected to enhance adhesion.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionPercent(85));

    def = this->add("min_bead_width", coPercent);
    def->label = L("Minimum wall width");
    def->category = L("Quality");
    def->tooltip = L("Width of the wall that will replace thin features (according to the Minimum feature size) "
        "of the model. If the Minimum wall width is thinner than the thickness of the feature,"
        " the wall will become as thick as the feature itself. "
        "It's expressed as a percentage over nozzle diameter.");
    def->sidetext = "%";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionPercent(85));

    def = this->add("filament_dev_ams_drying_ams_limitations", coStrings);
    def->set_default_value(new ConfigOptionStrings{""});

    def = this->add("filament_dev_ams_drying_temperature", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_ams_drying_time", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_ams_drying_heat_distortion_temperature", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_chamber_drying_bed_temperature", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_chamber_drying_time", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_drying_softening_temperature", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("filament_dev_drying_cooling_temperature", coFloats);
    def->set_default_value(new ConfigOptionFloats{0});

    // Declare retract values for filament profile, overriding the printer's extruder profile.
    for (auto& opt_key : filament_extruder_override_keys) {
        const std::string filament_prefix = "filament_";
        std::string extruder_raw_key = opt_key.substr(opt_key.find(filament_prefix) + filament_prefix.length());
        auto it_opt = options.find(extruder_raw_key);
        assert(it_opt != options.end());
        def = this->add_nullable(opt_key, it_opt->second.type);
        def->label 		= it_opt->second.label;
        def->full_label = it_opt->second.full_label;
        def->tooltip 	= it_opt->second.tooltip;
        def->sidetext   = it_opt->second.sidetext;
        def->enum_keys_map = it_opt->second.enum_keys_map;
        def->enum_labels   = it_opt->second.enum_labels;
        def->enum_values   = it_opt->second.enum_values;
        def->min        = it_opt->second.min;
        def->max        = it_opt->second.max;
        //BBS: shown specific filament retract config because we hide the machine retract into comDevelop mode
        if (opt_key =="filament_retraction_length"||
            opt_key=="filament_z_hop" ||
            opt_key== "filament_long_retractions_when_cut" ||
            opt_key=="filament_retraction_distances_when_cut")
            def->mode       = comSimple;
        else
            def->mode       = comAdvanced;
        switch (def->type) {
        case coFloats   : def->set_default_value(new ConfigOptionFloatsNullable  (static_cast<const ConfigOptionFloats*  >(it_opt->second.default_value.get())->values)); break;
        case coPercents : def->set_default_value(new ConfigOptionPercentsNullable(static_cast<const ConfigOptionPercents*>(it_opt->second.default_value.get())->values)); break;
        case coBools    : def->set_default_value(new ConfigOptionBoolsNullable   (static_cast<const ConfigOptionBools*   >(it_opt->second.default_value.get())->values)); break;
        case coEnums    : def->set_default_value(new ConfigOptionEnumsGenericNullable(static_cast<const ConfigOptionEnumsGeneric*   >(it_opt->second.default_value.get())->values)); break;
        default: assert(false);
        }
    }

    // ---- Multi-nozzle + pre-heat + nozzle-change (nc) config keys ----
    // These back 6-nozzle cluster grouping, the pre-heat/pre-cool time model and wipe-tower
    // nozzle-change handling. Defaults are no-ops for existing single-nozzle printers (all new
    // readers gate on extruder_max_nozzle_count > 1).
    def           = this->add("machine_hotend_change_time", coFloat);
    def->label    = L("Hotend change time");
    def->tooltip  = L("Time to change hotend.");
    def->sidetext = L_CONTEXT("s", "second");
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    // Printer-owned toggle selecting the time-aware grouping objective (flush + change/print
    // time) over the flush-only objective. Default false == today's flush-only grouping, so
    // absent/default is inert. Consumed by the grouping solver (SpeedInfo).
    // Orca: pinned to comDevelop (rather than the default comSimple) to match the sibling multi-nozzle
    // dev keys and keep it out of user selectors.
    def = this->add("group_algo_with_time", coBool);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("machine_prepare_compensation_time", coFloat);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloat(260));

    def = this->add("enable_pre_heating", coBool);
    def->set_default_value(new ConfigOptionBool(false));

    // Single-extruder multi-nozzle printers (H3C): every hotend on the rack is treated as its own
    // extruder, so a hotend swap counts as an extruder change for flushing, the prime tower and
    // pre-heating. Default off; set only by printer profiles.
    def = this->add("handle_hotend_as_extruder", coBool);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    // filament_max_temperature_drop_when_ec: inert (default {0}, passed into the injector context but
    // never consumed). Registered inert-only (comDevelop); not wired into any estimator read, and not
    // added to any per-variant expansion list.
    def = this->add("filament_max_temperature_drop_when_ec", coFloats);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats{0});

    def = this->add("hotend_cooling_rate", coFloats);
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{2});

    // Orca: cooling rate while the hotend sits parked on the rack, away from the toolhead (H3C).
    // Nil (the default) means "same as hotend_cooling_rate", so printers without a rack keep
    // their existing pre-heat timing.
    def = this->add("hotend_cooling_rate_on_rack", coFloats);
    def->nullable = true;
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloatsNullable{ ConfigOptionFloatsNullable::nil_value() });

    def = this->add("hotend_heating_rate", coFloats);
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{2});

    def           = this->add("filament_change_length_nc", coFloats);
    def->label    = L("Hotend change");
    def->tooltip  = L("When changing the hotend, it is recommended to extrude a certain length of filament from the original nozzle. This helps minimize nozzle oozing.");
    def->sidetext = L("mm");
    def->min      = 0;
    def->mode     = comAdvanced;
    def->set_default_value(new ConfigOptionFloats{10});

    def          = this->add("filament_ramming_travel_time", coFloats);
    def->label   = L("Extruder change");
    def->tooltip = L("To prevent oozing, the nozzle will perform a reverse travel movement for a certain period after "
                     "the ramming is complete. The setting define the travel time.");
    def->mode    = comAdvanced;
    def->sidetext = "s";
    def->min      = 0;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def           = this->add("filament_pre_cooling_temperature", coInts);
    def->label    = L("Extruder change");
    def->tooltip  = L("To prevent oozing, the nozzle temperature will be cooled during ramming. Therefore, the ramming time must be greater than the cooldown time. 0 means disabled.");
    def->mode     = comAdvanced;
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min      = 0;
    def->nullable = true;
    def->set_default_value(new ConfigOptionIntsNullable{0});

    def           = this->add("filament_ramming_volumetric_speed", coFloats);
    def->label    = L("Extruder change");
    def->tooltip  = L("The maximum volumetric speed for ramming before extruder change, where -1 means using the maximum volumetric speed.");
    def->sidetext = L("mm³/s");
    def->min      = -1;
    def->max      = 200;
    def->mode     = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{-1});

    def           = this->add("filament_ramming_travel_time_nc", coFloats);
    def->label    = L("Hotend change");
    def->tooltip  = L("To prevent oozing, the nozzle will perform a reverse travel movement for a certain period after "
                       "the ramming is complete. The setting define the travel time.");
    def->mode     = comAdvanced;
    def->sidetext = "s";
    def->min      = 0;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def          = this->add("filament_pre_cooling_temperature_nc", coInts);
    def->label   = L("Hotend change");
    def->tooltip = L(
        "To prevent oozing, the nozzle temperature will be cooled during ramming. 0 means disabled.\n\nNote: only a cooldown command and fan activation are triggered, reaching the target temperature is not guaranteed.");
    def->mode     = comAdvanced;
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->min      = 0;
    def->nullable = true;
    def->set_default_value(new ConfigOptionIntsNullable{0});

    def           = this->add("filament_ramming_volumetric_speed_nc", coFloats);
    def->label    = L("Hotend change");
    def->tooltip  = L("The maximum volumetric speed for ramming before a hotend change, where -1 means using the maximum volumetric speed.");
    def->sidetext = L("mm³/s");
    def->min      = -1;
    def->max      = 200;
    def->mode     = comAdvanced;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{-1});

    def = this->add("filament_retract_length_nc", coFloats);
    def->label = L("length when change hotend");
    def->tooltip = L("When this retraction value is modified, it will be used as the amount of filament retracted "
                   "inside the hotend before changing hotends.");
    def->sidetext = L("mm");
    def->mode = comDevelop;
    def->nullable = true;
    def->min = 0;
    def->max = 18;
    def->set_default_value(new ConfigOptionFloatsNullable { 10. });

    def = this->add("extruder_max_nozzle_count", coInts);
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionIntsNullable{ 1 });

    // Bambu Studio's key for the rack position of the hotend the AMS feeds on a hotend rack printer (H3C), negative for
    // none; the machine topology keeps the feed in MaterialUnit::lane_nozzles.
    def = this->add("ams_nozzle_idx", coInts);
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionInts{ 0 });

    // Printer flag gating the fast-purge mode selector in the Multi-Filament
    // UI. comDevelop, default false; profiles of printers that support fast purge
    // enable it, which shows the purge-mode selector for those printers.
    def = this->add("support_fast_purge_mode", coBool);
    def->label = L("Support fast purge mode");
    def->tooltip = L("Whether this printer supports fast purge mode with optimized temperature and multiplier.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionBool(false));

    // Used by the Type1 wipe tower: filament_prime_volume on a filament change,
    // filament_prime_volume_nc on a hotend/nozzle change. Type2 uses prime_volume instead.
    def = this->add("filament_prime_tower_speed_factor_curve", coStrings);
    def->label = L("Prime tower wipe speed factors");
    def->tooltip = L("Enter comma-separated fractions of the target wipe speed, one per wipe line. The last value applies to any remaining lines.");
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionStrings{""});

    def           = this->add("filament_prime_volume", coFloats);
    def->label    = L("Filament change");
    def->tooltip  = L("The volume of material required to prime the extruder on the tower, excluding a hotend change.");
    def->sidetext = L("mm³");
    def->min      = 1.0;
    def->mode     = comSimple;
    def->set_default_value(new ConfigOptionFloats{45.});

    def           = this->add("filament_prime_volume_nc", coFloats);
    def->label    = L("Hotend change");
    def->tooltip  = L("The volume of material required to prime the extruder for a hotend change on the tower.");
    def->sidetext = L("mm³");
    def->min      = 1.0;
    def->mode     = comSimple;
    def->set_default_value(new ConfigOptionFloats{60.});

    def = this->add("min_temperature_when_ec", coFloats);
    def->label = L("Idle hotend temperature floor");
    def->tooltip = L("Lowest temperature a hotend parked on the rack is cooled to while it holds this filament. A negative value sets no floor.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->mode = comDevelop;
    def->set_default_value(new ConfigOptionFloats{-1.});

    def = this->add("filament_preheat_temperature_delta", coFloats);
    def->label = L("Preheat temperature delta");
    def->tooltip = L("Temperature delta applied during pre-heating before tool change.");
    def->sidetext = L(u8"\u2103" /* °C */);	// degrees Celsius, CIS languages need translation
    def->mode = comDevelop;
    def->nullable = true;
    def->set_default_value(new ConfigOptionFloatsNullable{0});

    def = this->add("detect_narrow_internal_solid_infill", coBool);
    def->label = L("Detect narrow internal solid infills");
    def->category = L("Strength");
    def->tooltip = L("This option will auto-detect narrow internal solid infill areas. "
                     "If enabled, the concentric pattern will be used for the area to speed up printing. "
                     "Otherwise, the rectilinear pattern will be used by default.");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));
}

void PrintConfigDef::init_extruder_option_keys()
{
    // ConfigOptionFloats, ConfigOptionPercents, ConfigOptionBools, ConfigOptionStrings
    m_extruder_option_keys = {
        "default_filament_profile",
        "default_nozzle_volume_type",
        "deretraction_speed",
        "extruder_colour",
        "extruder_offset",
        "extruder_printable_height",
        "extruder_type",
        "long_retractions_when_cut",
        "max_layer_height",
        "min_layer_height",
        "nozzle_diameter",
        "nozzle_flush_dataset",
        "nozzle_type",
        "nozzle_volume",
        "retract_after_wipe",
        "retract_before_wipe",
        "retract_length_toolchange",
        "retract_lift_above",
        "retract_lift_below",
        "retract_lift_enforce",
        "retract_restart_extra",
        "retract_restart_extra_toolchange",
        "retract_when_changing_layer",
        "retraction_distances_when_cut",
        "retraction_length",
        "retraction_minimum_travel",
        "retraction_speed",
        "travel_slope",
        "wipe",
        "wipe_distance",
        "z_hop",
        "z_hop_types"
    };

    m_extruder_retract_keys = {
        "deretraction_speed",
        "long_retractions_when_cut",
        "retract_after_wipe",
        "retract_before_wipe",
        "retract_length_toolchange",
        "retract_lift_above",
        "retract_lift_below",
        "retract_lift_enforce",
        "retract_restart_extra",
        "retract_restart_extra_toolchange",
        "retract_when_changing_layer",
        "retraction_distances_when_cut",
        "retraction_length",
        "retraction_minimum_travel",
        "retraction_speed",
        "travel_slope",
        "wipe",
        "wipe_distance",
        "z_hop",
        "z_hop_types"
    };
    assert(std::is_sorted(m_extruder_retract_keys.begin(), m_extruder_retract_keys.end()));
}

void PrintConfigDef::init_sla_params()
{
    ConfigOptionDef* def;

    // SLA Printer settings

    def = this->add("display_width", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    def->min = 1;
    def->set_default_value(new ConfigOptionFloat(120.));

    def = this->add("display_height", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    def->min = 1;
    def->set_default_value(new ConfigOptionFloat(68.));

    def = this->add("display_pixels_x", coInt);
    //def->full_label = L("");
    def->label = L_CONTEXT("X", "Axis");
    //def->tooltip = L("");
    def->min = 100;
    def->set_default_value(new ConfigOptionInt(2560));

    def = this->add("display_pixels_y", coInt);
    //def->full_label = L("");
    def->label = L_CONTEXT("Y", "Axis");
    //def->tooltip = L("");
    def->min = 100;
    def->set_default_value(new ConfigOptionInt(1440));

    def = this->add("display_mirror_x", coBool);
    //def->full_label = L("");
    //def->label = L("");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("display_mirror_y", coBool);
    //def->full_label = L("");
    //def->label = L("");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("display_orientation", coEnum);
    //def->label = L("");
    //def->tooltip = L("");
    def->enum_keys_map = &ConfigOptionEnum<SLADisplayOrientation>::get_enum_values();
    def->enum_values.push_back("landscape");
    def->enum_values.push_back("portrait");
    def->enum_labels.push_back(" ");
    def->enum_labels.push_back(" ");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SLADisplayOrientation>(sladoPortrait));

    def = this->add("fast_tilt_time", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.));

    def = this->add("slow_tilt_time", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(8.));

    def = this->add("area_fill", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(50.));

    def = this->add("relative_correction", coFloats);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats( { 1., 1.} ));

    def = this->add("relative_correction_x", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("relative_correction_y", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("relative_correction_z", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("absolute_correction", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("elefant_foot_min_width", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("gamma_correction", coFloat);
    //def->label = L("");
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));


    // SLA Material settings.

    def = this->add("material_colour", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->gui_type = ConfigOptionDef::GUIType::color;
    def->set_default_value(new ConfigOptionString("#29B2B2"));

    def = this->add("material_type", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->gui_type = ConfigOptionDef::GUIType::f_enum_open;   // TODO: ???
    def->gui_flags = "show_value";
    def->enum_values.push_back("Tough");
    def->enum_values.push_back("Flexible");
    def->enum_values.push_back("Casting");
    def->enum_values.push_back("Dental");
    def->enum_values.push_back("Heat-resistant");
    def->set_default_value(new ConfigOptionString("Tough"));

    def = this->add("initial_layer_height", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.3));

    def = this->add("bottle_volume", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 50;
    def->set_default_value(new ConfigOptionFloat(1000.0));

    def = this->add("bottle_weight", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("material_density", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("bottle_cost", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("faded_layers", coInt);
    //def->label = L("");
    //def->tooltip = L("");
    def->min = 3;
    def->max = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(10));

    def = this->add("min_exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("max_exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(100));

    def = this->add("exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(10));

    def = this->add("min_initial_exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("max_initial_exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(150));

    def = this->add("initial_exposure_time", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(15));

    def = this->add("material_correction", coFloats);
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloats( { 1., 1., 1. } ));

    def = this->add("material_correction_x", coFloat);
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("material_correction_y", coFloat);
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("material_correction_z", coFloat);
    //def->full_label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("material_vendor", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("default_sla_material_profile", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("sla_material_settings_id", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("default_sla_print_profile", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("sla_print_settings_id", coString);
    //def->label = L("");
    //def->tooltip = L("");
    def->set_default_value(new ConfigOptionString());
    def->cli = ConfigOptionDef::nocli;

    def = this->add("supports_enable", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("support_head_front_diameter", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.4));

    def = this->add("support_head_penetration", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->mode = comAdvanced;
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(0.2));

    def = this->add("support_head_width", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 20;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("support_pillar_diameter", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 15;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("support_small_pillar_diameter_percent", coPercent);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 1;
    def->max = 100;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionPercent(50));

    def = this->add("support_max_bridges_on_pillar", coInt);
    //def->label = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->max = 50;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionInt(3));

    def = this->add("support_pillar_connection_mode", coEnum);
    //def->label = L("");
    //def->tooltip = L("");
    def->enum_keys_map = &ConfigOptionEnum<SLAPillarConnectionMode>::get_enum_values();
    def->enum_values.push_back("zigzag");
    def->enum_values.push_back("cross");
    def->enum_values.push_back("dynamic");
    def->enum_labels.push_back(" ");
    def->enum_labels.push_back(" ");
    def->enum_labels.push_back(" ");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SLAPillarConnectionMode>(slapcmDynamic));

    def = this->add("support_buildplate_only", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("support_pillar_widening_factor", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.0));

    def = this->add("support_base_diameter", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 30;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(4.0));

    def = this->add("support_base_height", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.0));

    def = this->add("support_base_safety_distance", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("support_critical_angle", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 90;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(45));

    def = this->add("support_max_bridge_length", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(15.0));

    def = this->add("support_max_pillar_link_distance", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;   // 0 means no linking
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(10.0));

    def = this->add("support_object_elevation", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 150; // This is the max height of print on SL1
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(5.0));

    def = this->add("support_points_density_relative", coInt);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->set_default_value(new ConfigOptionInt(100));

    def = this->add("support_points_minimal_distance", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->set_default_value(new ConfigOptionFloat(1.));

    def = this->add("pad_enable", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("pad_wall_thickness", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 30;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(2.0));

    def = this->add("pad_wall_height", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->category = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 30;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.));

    def = this->add("pad_brim_size", coFloat);
    //def->label = L("");
    //def->tooltip = L("");
    //def->category = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 30;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1.6));

    def = this->add("pad_max_merge_distance", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(50.0));

    def = this->add("pad_wall_slope", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 45;
    def->max = 90;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(90.0));

    def = this->add("pad_around_object", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("pad_around_object_everywhere", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("pad_object_gap", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(1));

    def = this->add("pad_object_connector_stride", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(10));

    def = this->add("pad_object_connector_width", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("pad_object_connector_penetration", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 0;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.3));

    def = this->add("hollowing_enable", coBool);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("hollowing_min_thickness", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    //def->sidetext = "";
    def->min = 1;
    def->max = 10;
    def->mode = comSimple;
    def->set_default_value(new ConfigOptionFloat(3.));

    def = this->add("hollowing_quality", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->min = 0;
    def->max = 1;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(0.5));

    def = this->add("hollowing_closing_distance", coFloat);
    //def->label = L("");
    //def->category = L("");
    //def->tooltip = L("");
    def->sidetext = L("mm");	// millimeters, CIS languages need translation
    def->min = 0;
    def->max = 10;
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionFloat(2.0));

    def = this->add("material_print_speed", coEnum);
    //def->label = L("");
    //def->tooltip = L("");
    def->enum_keys_map = &ConfigOptionEnum<SLAMaterialSpeed>::get_enum_values();
    def->enum_values.push_back("slow");
    def->enum_values.push_back("fast");
    def->enum_labels.push_back(" ");
    def->enum_labels.push_back(" ");
    def->mode = comAdvanced;
    def->set_default_value(new ConfigOptionEnum<SLAMaterialSpeed>(slamsFast));
}

void PrintConfigDef::handle_legacy(t_config_option_key &opt_key, std::string &value)
{
    //BBS: handle legacy options
    if (opt_key == "curr_bed_type" && value == "SuperTack Plate") {
        value = "Supertack Plate";
    } else if (opt_key == "enable_wipe_tower") {
        opt_key = "enable_prime_tower";
    } else if (opt_key == "wipe_tower_width") {
        opt_key = "prime_tower_width";
    } else if (opt_key == "wiping_volume") {
        opt_key = "prime_volume";
    } else if (opt_key == "wipe_tower_brim_width") {
        opt_key = "prime_tower_brim_width";
    } else if (opt_key == "tool_change_gcode") {
        opt_key = "change_filament_gcode";
    } else if (opt_key == "bridge_fan_speed") {
        opt_key = "overhang_fan_speed";
    } else if (opt_key == "tpms_adaptive") {
        opt_key = "adaptive_infill_mode";
    } else if (opt_key == "tpms_interior_density") {
        opt_key = "adaptive_infill_interior_density";
    } else if (opt_key == "tpms_adaptive_gradient") {
        opt_key = "adaptive_infill_gradient";
    } else if (opt_key == "infill_extruder" || opt_key == "sparse_infill_filament") {
        // ORCA: legacy feature-filament selector. Pre-2.4.0-dev these keys were 1-based and the
        // default value "1" meant "the first/active filament". The current scheme uses a dedicated
        // key where 0 = "Default" (inherit the object/part filament) and 1..N = explicit filament.
        // Renaming to the new *_id key here means every config (process presets, 3mf project
        // settings, imported gcode) is translated uniformly on load - not just the version-gated
        // 3mf paths the old bespoke migration covered - and a brand-new key can never be misread as
        // a legacy default. Map the legacy default "1" to "0" (inherit); keep explicit values >1.
        opt_key = "sparse_infill_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "solid_infill_extruder" || opt_key == "solid_infill_filament") {
        opt_key = "internal_solid_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "top_solid_infill_filament") {
        opt_key = "top_surface_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "bottom_solid_infill_filament") {
        opt_key = "bottom_surface_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "perimeter_extruder" || opt_key == "wall_filament" || opt_key == "wall_filament_id") {
        opt_key = "outer_wall_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "inner_wall_filament") {
        opt_key = "inner_wall_filament_id";
        if (value == "1") value = "0";
    } else if (opt_key == "outer_wall_filament") {
        opt_key = "outer_wall_filament_id";
        if (value == "1") value = "0";
    }else if(opt_key == "wipe_tower_extruder") {
        opt_key = "wipe_tower_filament";
    }else if (opt_key == "support_material_extruder") {
        opt_key = "support_filament";
    } else if (opt_key == "support_material_interface_extruder") {
        opt_key = "support_interface_filament";
    } else if (opt_key == "support_material_angle") {
        opt_key = "support_angle";
    } else if (opt_key == "support_material_enforce_layers") {
        opt_key = "enforce_support_layers";
    } else if ((opt_key == "initial_layer_print_height"   ||
                opt_key == "initial_layer_speed"          ||
                opt_key == "internal_solid_infill_speed"  ||
                opt_key == "top_surface_speed"            ||
                opt_key == "support_interface_speed"      ||
                opt_key == "outer_wall_speed"             ||
                opt_key == "support_object_xy_distance")     && value.find("%") != std::string::npos) {
        //BBS: this is old profile in which value is expressed as percentage.
        //But now these key-value must be absolute value.
        //Reset to default value by erasing these key to avoid parsing error.
        opt_key = "";
    } else if (opt_key == "inherits_cummulative") {
        opt_key = "inherits_group";
    } else if (opt_key == "compatible_printers_condition_cummulative") {
        opt_key = "compatible_machine_expression_group";
    } else if (opt_key == "compatible_prints_condition_cummulative") {
        opt_key = "compatible_process_expression_group";
    } else if (opt_key == "cooling") {
        opt_key = "slow_down_for_layer_cooling";
    } else if (opt_key == "timelapse_no_toolhead") {
        opt_key = "timelapse_type";
    } else if (opt_key == "timelapse_type" && value == "2") {
        // old file "0" is None, "2" is Traditional
        // new file "0" is Traditional, erase "2"
        value = "0";
    } else if (opt_key == "support_type" && value == "normal") {
        value = "normal(manual)";
    } else if (opt_key == "support_type" && value == "tree") {
        value = "tree(manual)";
    } else if (opt_key == "support_type" && value == "hybrid(auto)") {
        value = "tree(auto)";
    } else if (opt_key == "support_base_pattern" && value == "none") {
        value = "hollow";
    } else if (opt_key == "tree_support_wall_count" && value == "-1") {
        value = "0";
    } else if (opt_key == "different_settings_to_system") {
        std::string copy_value = value;
        copy_value.erase(std::remove(copy_value.begin(), copy_value.end(), '\"'), copy_value.end()); // remove '"' in string
        std::set<std::string> split_keys = SplitStringAndRemoveDuplicateElement(copy_value, ";");
        for (std::string split_key : split_keys) {
            std::string copy_key = split_key, copy_value = "";
            handle_legacy(copy_key, copy_value);
            if (copy_key != split_key) {
                ReplaceString(value, split_key, copy_key);
            }
        }
    } else if (opt_key == "overhang_fan_threshold" && value == "5%") {
        value = "10%";
    } else if ((opt_key == "top_surface_pattern" || opt_key == "bottom_surface_pattern" || opt_key == "internal_solid_infill_pattern") &&
               value == "globalmonotonicline") { // Bambu Studio
        value = "monotonicline";
    } else if( opt_key == "wall_infill_order" ) {
        if (value == "inner wall/outer wall/infill" || value == "infill/inner wall/outer wall") {
            opt_key = "wall_sequence";
            value = "inner wall/outer wall";
        } else if (value == "outer wall/inner wall/infill" || value == "infill/outer wall/inner wall") {
            opt_key = "wall_sequence";
            value = "outer wall/inner wall";
        } else if (value == "inner-outer-inner wall/infill") {
            opt_key = "wall_sequence";
            value = "inner-outer-inner wall";
        } else {
            opt_key = "wall_sequence";
        }
    } else if (opt_key == "nozzle_volume_type"
        || opt_key == "default_nozzle_volume_type"
        || opt_key == "printer_extruder_variant"
        || opt_key == "print_extruder_variant"
        || opt_key == "filament_extruder_variant"
        || opt_key == "extruder_variant_list") {
        ReplaceString(value, "Normal", "Standard");
        ReplaceString(value, "Big Traffic", "High Flow");
    }
    else if (opt_key == "extruder_type") {
        ReplaceString(value, "DirectDrive", "Direct Drive");
    }
    else if (opt_key == "enable_power_loss_recovery") {
        if (value == "1" || boost::iequals(value, "true")) {
            value = "enable";
        } else if (value == "0" || boost::iequals(value, "false")) {
            value = "disable";
        }
    }
    else if (opt_key == "enable_arc_fitting") {
        if (value == "1" || boost::iequals(value, "true")) {
            value = "enabled";
        } else if (value == "0" || boost::iequals(value, "false")) {
            value = "disabled";
        }
    }
    else if(opt_key == "ensure_vertical_shell_thickness") {
        if(value == "1") {
            value = "ensure_all";
        }
        else if (value == "0"){
            value = "ensure_moderate";
        }
    } else if (opt_key == "rotate_solid_infill_direction") {
        opt_key = "solid_infill_rotate_template";
        if (value == "1") {
            value = "0,90";
        } else if (value == "0") {
            value = "0";
        }
    } else if (opt_key == "sparse_infill_anchor") {
        opt_key = "infill_anchor";
    } else if (opt_key == "sparse_infill_anchor_max") {
        opt_key = "infill_anchor_max";
    } else if (opt_key == "chamber_temperatures") {
        opt_key = "chamber_temperature";
    } else if (opt_key == "thumbnail_size") {
        opt_key = "thumbnails";
    } else if (opt_key == "top_one_wall_type" && value != "none") {
        opt_key = "only_one_wall_top";
        value = "1";
    } else if (opt_key == "initial_layer_flow_ratio") {
        opt_key = "bottom_solid_infill_flow_ratio";
    } else if (opt_key == "ironing_direction") {
        opt_key = "ironing_angle";
    } else if (opt_key == "ironing_angle" && boost::starts_with(value, "-")) {
        value = "0";
    } else if (opt_key == "counterbole_hole_bridging") {
        opt_key = "counterbore_hole_bridging";
    } else if (opt_key == "draft_shield" && value == "limited") {
        value = "disabled";
    } else if ((opt_key == "sparse_infill_pattern"         ||
                opt_key == "top_surface_pattern"           ||
                opt_key == "bottom_surface_pattern"        ||
                opt_key == "internal_solid_infill_pattern" ||
                opt_key == "ironing_pattern"               ||
                opt_key == "support_ironing_pattern") && value == "zig-zag") {
        value = "rectilinear";
    } else if (opt_key == "filament_map_mode") {
        if (value == "Auto") value = "Auto For Flush";
    }
    else if (opt_key == "filament_type"){
        std::vector<std::string> type_list;
        std::stringstream ss(value);
        std::string token;
        bool rebuild_value = false;
        while (std::getline(ss, token, ';')) {
            if (token.size() >= 2 && token.front() == '"' && token.back() == '"')
                token = token.substr(1, token.size() - 2);
            if (token == "ASA-Aero") {
                token = "ASA-AERO";
                rebuild_value = true;
            }
            type_list.emplace_back(token);
        }
        if (rebuild_value) {
            value.clear();
            for (size_t idx = 0; idx < type_list.size(); ++idx) {
                if (idx != 0)
                    value += ';';
                value += "\"" + type_list[idx] + "\"";
            }
        }
    }
    // Orca: Rename wipe tower ribs related options
    else if (opt_key == "prime_tower_rib_wall") {
        if (value == "1") {
            opt_key = "wipe_tower_wall_type";
            value   = "rib";
        } else {
            opt_key = "";
        }
    } else if (opt_key == "prime_tower_extra_rib_length") {
        opt_key = "wipe_tower_extra_rib_length";
    } else if (opt_key == "prime_tower_rib_width") {
        opt_key = "wipe_tower_rib_width";
    } else if (opt_key == "prime_tower_fillet_wall") {
        opt_key = "wipe_tower_fillet_wall";
    } else if (opt_key == "extruder_clearance_max_radius") {
        opt_key = "extruder_clearance_radius";
    } else if (opt_key == "machine_switch_extruder_time") {
        opt_key = "machine_tool_change_time";
    }
    else if (opt_key == "wall_direction" && value == "auto") {
        value = "ccw";
    }
    // Orca: the IDEX/IQEX parallel printing keys shipped to testers as ixex_* before the feature
    // was renamed IMEX, and the two clearance keys were renamed again to say what they measure:
    // nozzle to carriage edge on the collision side, not the carriage's full width. Without this
    // an existing printer profile loses every one of these values silently.
    // is_ixex is the master gate: without it every other key below migrates into a feature that
    // stays switched off, which is worse than losing them all, because the settings then look
    // configured. ixex_primary_col/_row are the only era-1 keys with no modern counterpart (the
    // primary is a role in the mode's tools string now); they were never in an option list, so no
    // saved file carries them, and the has() check at the end of this function drops them anyway.
    else if (opt_key == "is_ixex") {
        opt_key = "is_imex";
    } else if (opt_key.compare(0, 5, "ixex_") == 0) {
        opt_key = "imex_" + opt_key.substr(5);
        if (opt_key == "imex_carriage_width_x")
            opt_key = "imex_nozzle_clearance_x";
        else if (opt_key == "imex_carriage_width_y")
            opt_key = "imex_nozzle_clearance_y";
    }

    // Ignore the following obsolete configuration keys:
    static std::set<std::string> ignore = {
        "acceleration", "scale", "rotate", "duplicate", "duplicate_grid",
        "bed_size",
        "print_center", "g0", "wipe_tower_per_color_wipe", 
        "support_sharp_tails","support_remove_small_overhangs", "support_with_sheath",
        "tree_support_collision_resolution", "tree_support_with_infill",
        "max_volumetric_speed", "max_print_speed",
        "support_closing_radius",
        "remove_freq_sweep", "remove_bed_leveling", "remove_extrusion_calibration",
        "support_transition_line_width", "support_transition_speed", "bed_temperature", "bed_temperature_initial_layer",
        "can_switch_nozzle_type", "can_add_auxiliary_fan", "extra_flush_volume", "spaghetti_detector", "adaptive_layer_height",
        "z_hop_type", "z_lift_type", "bed_temperature_difference","long_retraction_when_cut",
        "retraction_distance_when_cut",
        "internal_bridge_support_thickness", "top_area_threshold", "reduce_wall_solid_infill","filament_load_time","filament_unload_time",
        "smooth_coefficient", "overhang_totally_speed", "silent_mode",
        "overhang_speed_classic",
        "anisotropic_surfaces", // superseded by top_surface_fill_order / bottom_surface_fill_order
        // Belt printer keys retired before the first release: the global-mode and
        // back-transform switches are presumed on, and the pre-slice axis remap, the
        // support Z offset mode, the support floor mode (always on) and the first-layer
        // plane evaluator were removed.
        "belt_slice_rotation_global", "preslice_remap_x", "preslice_remap_y", "preslice_remap_z", "preslice_remap_global",
        "belt_support_z_offset_mode", "first_layer_plane", "first_layer_plane_offset",
        "belt_preslice_global", "gcode_back_transform", "belt_support_floor_mode", "first_layer_plane_thickness",
    };

    if (ignore.find(opt_key) != ignore.end()) {
        opt_key = "";
        return;
    }

    if (! print_config_def.has(opt_key)) {
        opt_key = "";
        return;
    }
}

// Called after a config is loaded as a whole.
// Perform composite conversions, for example merging multiple keys into one key.
// Don't convert single options here, implement such conversion in PrintConfigDef::handle_legacy() instead.
void PrintConfigDef::handle_legacy_composite(DynamicPrintConfig &config)
{
    if (config.has("thumbnails")) {
        std::string extention;
        if (config.has("thumbnails_format")) {
            if (const ConfigOptionDef* opt = config.def()->get("thumbnails_format")) {
                extention = opt->enum_values.at(config.option("thumbnails_format")->getInt());
            }
        }

        std::string thumbnails_str = config.opt_string("thumbnails");
        auto [thumbnails_list, errors] = GCodeThumbnails::make_and_check_thumbnail_list(thumbnails_str, extention);

        if (errors != enum_bitmask<ThumbnailError>()) {
            // TRN %1% is a parameter name, %2% its value.
            std::string error_str = "\n" + Slic3r::format(_u8L("Invalid value provided for parameter %1%: %2%"), "thumbnails", thumbnails_str);
            error_str += GCodeThumbnails::get_error_string(errors);
            throw BadOptionValueException(error_str);
        }

        if (!thumbnails_list.empty()) {
            const auto& extentions = ConfigOptionEnum<GCodeThumbnailsFormat>::get_enum_names();
            thumbnails_str.clear();
            for (const auto& [ext, size] : thumbnails_list)
                thumbnails_str += Slic3r::format("%1%x%2%/%3%, ", size.x(), size.y(), extentions[int(ext)]);
            thumbnails_str.resize(thumbnails_str.length() - 2);

            config.set_key_value("thumbnails", new ConfigOptionString(thumbnails_str));
        }
    }

    if (config.has("wiping_volumes_matrix") && !config.has("wiping_volumes_use_custom_matrix")) {
        // This is apparently some pre-2.7.3 config, where the wiping_volumes_matrix was always used.
        // The 2.7.3 introduced an option to use defaults derived from config. In case the matrix
        // contains only default values, switch it to default behaviour. The default values
        // were zeros on the diagonal and 140 otherwise.
        std::vector<double> matrix = config.opt<ConfigOptionFloats>("wiping_volumes_matrix")->values;
        int num_of_extruders = int(std::sqrt(matrix.size()) + 0.5);
        int i = -1;
        bool custom = false;
        for (int j = 0; j < int(matrix.size()); ++j) {
            if (j % num_of_extruders == 0)
                ++i;
            if (i != j % num_of_extruders && !is_approx(matrix[j], 140.)) {
                custom = true;
                break;
            }
        }
        config.set_key_value("wiping_volumes_use_custom_matrix", new ConfigOptionBool(custom));
    }

    // Orca: a config saved before a key joined filament_options_with_variant stores it once per filament
    // rather than once per filament variant, and one exported by an older CLI may store a single value.
    normalize_filament_values_to_variants(config);
}

const PrintConfigDef print_config_def;

//todo
std::set<std::string> print_options_with_variant = {
    "initial_layer_speed",
    "initial_layer_infill_speed",
    "outer_wall_speed",
    "inner_wall_speed",
    "small_perimeter_speed",  //coFloatsOrPercents
    "small_perimeter_threshold",
    "small_support_perimeter_speed",  //coFloatsOrPercents
    "small_support_perimeter_threshold",
    "sparse_infill_speed",
    "internal_solid_infill_speed",
    "top_surface_speed",
    "enable_overhang_speed", //coBools
    "overhang_0_4_speed",
    "overhang_1_4_speed",
    "overhang_2_4_speed",
    "overhang_3_4_speed",
    "overhang_4_4_speed",
    "slowdown_for_curled_perimeters",
    "allow_overhang_speedup",
    "bridge_speed",
    "internal_bridge_speed",
    "wave_bridge_speed", //coFloatsOrPercents
    "gap_infill_speed",
    "support_speed",
    "support_interface_speed",
    "initial_layer_volumetric_flow", //coFloatsOrPercents
    "initial_layer_infill_volumetric_flow",
    "outer_wall_volumetric_flow",
    "inner_wall_volumetric_flow",
    "sparse_infill_volumetric_flow",
    "internal_solid_infill_volumetric_flow",
    "top_surface_volumetric_flow",
    "gap_infill_volumetric_flow",
    "support_volumetric_flow",
    "support_interface_volumetric_flow",
    "bridge_volumetric_flow",
    "internal_bridge_volumetric_flow",
    "travel_speed",
    "travel_speed_z",
    "initial_layer_travel_speed",
    "default_acceleration",
    "bridge_acceleration",
    "travel_acceleration",
    "initial_layer_travel_acceleration",
    "initial_layer_acceleration",
    "outer_wall_acceleration",
    "inner_wall_acceleration",
    "sparse_infill_acceleration", //coFloatsOrPercents
    "internal_solid_infill_acceleration", //coFloatsOrPercents
    "top_surface_acceleration",
    "default_jerk",
    "outer_wall_jerk",
    "inner_wall_jerk",
    "infill_jerk",
    "top_surface_jerk",
    "initial_layer_jerk",
    "travel_jerk",
    "initial_layer_travel_jerk",
    "default_junction_deviation",
    "print_extruder_id", //coInts
    "print_extruder_variant", //coStrings
    "top_solid_infill_flow_ratio"
};

std::set<std::string> filament_options_with_variant = {
    "filament_flow_ratio",
    "filament_max_volumetric_speed",
    "filament_max_external_volumetric_speed",
    // Per-variant ramming / pre-cooling / nozzle-change filament overrides
    "filament_ramming_volumetric_speed",
    "filament_pre_cooling_temperature",
    "filament_ramming_travel_time",
    "filament_ramming_volumetric_speed_nc",
    "filament_pre_cooling_temperature_nc",
    "filament_ramming_travel_time_nc",
    "filament_retract_length_nc",
    "filament_preheat_temperature_delta",
    //"filament_extruder_id",
    "filament_extruder_variant",
    "filament_retraction_length",
    "filament_z_hop",
    "filament_z_hop_types",
    "filament_retract_lift_above",
    "filament_retract_lift_below",
    "filament_retract_lift_enforce",
    "filament_retract_restart_extra",
    "filament_retract_length_toolchange",
    "filament_retract_restart_extra_toolchange",
    "filament_retraction_speed",
    "filament_deretraction_speed",
    "filament_retraction_minimum_travel",
    "filament_retract_when_changing_layer",
    "filament_wipe",
    //BBS
    "filament_wipe_distance",
    "filament_retract_before_wipe",
    // Orca
    "filament_retract_after_wipe",
    //BBS
    "filament_long_retractions_when_cut",
    "filament_retraction_distances_when_cut",
    "long_retractions_when_ec",
    "retraction_distances_when_ec",
    "nozzle_temperature_initial_layer",
    "nozzle_temperature",
    "filament_flush_volumetric_speed",
    "filament_flush_temp",
    "filament_cooling_before_tower",
    "volumetric_speed_coefficients",
    "filament_adaptive_volumetric_speed",
    "filament_ironing_flow",
    "filament_ironing_spacing",
    "filament_ironing_inset",
    "filament_ironing_speed",
    // Orca: pressure advance
    "enable_pressure_advance",
    "pressure_advance",
    "adaptive_pressure_advance",
    "adaptive_pressure_advance_model",
    "adaptive_pressure_advance_overhangs",
    "adaptive_pressure_advance_bridges",
    // Orca: cooling fans, multi-tool ramming and recommended nozzle temperature range
    "fan_min_speed",
    "fan_max_speed",
    "additional_cooling_fan_speed",
    "filament_minimal_purge_on_wipe_tower",
    "filament_multitool_ramming",
    "filament_multitool_ramming_volume",
    "filament_multitool_ramming_flow",
    "nozzle_temperature_range_low",
    "nozzle_temperature_range_high",
    "activate_air_filtration",
    "activate_air_filtration_during_print",
    "activate_air_filtration_on_completion",
    "during_print_exhaust_fan_speed",
    "complete_print_exhaust_fan_speed"
};

// Parameters that are the same as the number of extruders
std::set<std::string> printer_extruder_options = {
    "extruder_type",
    "nozzle_diameter",
    "default_nozzle_volume_type",
    "extruder_printable_area",
    "extruder_bed_exclude_volumes",
    "extruder_printable_height",
    "min_layer_height",
    "max_layer_height",
    "extruder_max_nozzle_count"     // Per-extruder max (sub-)nozzle count
};

std::set<std::string> printer_options_with_variant_1 = {
    "nozzle_volume",
    "retraction_length",
    "z_hop",
    "travel_slope",
    "retract_lift_above",
    "retract_lift_below",
    "retract_lift_enforce",
    "z_hop_types",
    "retraction_speed",
    "deretraction_speed",
    "retraction_minimum_travel",
    "retract_when_changing_layer",
    "wipe",
    "wipe_distance",
    "retract_before_wipe",
    // Orca:
    "retract_after_wipe",
    "retract_length_toolchange",
    "retract_restart_extra",
    "retract_restart_extra_toolchange",
    "long_retractions_when_cut",
    "retraction_distances_when_cut",
    "nozzle_volume",
    "nozzle_type",
    "printer_extruder_id",
    "printer_extruder_variant",
    // Per-variant hotend heat-up / cool-down rates (pre-heat time model)
    "hotend_cooling_rate",
    "hotend_cooling_rate_on_rack",
    "hotend_heating_rate",
    "nozzle_flush_dataset"
};

//options with silient mode
std::set<std::string> printer_options_with_variant_2 = {
    "machine_max_acceleration_x",
    "machine_max_acceleration_y",
    "machine_max_acceleration_z",
    "machine_max_acceleration_e",
    "machine_max_acceleration_extruding",
    "machine_max_acceleration_retracting",
    "machine_max_acceleration_travel",
    "machine_max_speed_x",
    "machine_max_speed_y",
    "machine_max_speed_z",
    "machine_max_speed_e",
    "machine_max_jerk_x",
    "machine_max_jerk_y",
    "machine_max_jerk_z",
    "machine_max_jerk_e",
    "machine_max_junction_deviation",
};

std::set<std::string> empty_options;

std::set<std::string> filament_dev_options = {
    "filament_dev_ams_drying_ams_limitations",
    "filament_dev_ams_drying_temperature",
    "filament_dev_ams_drying_time",
    "filament_dev_ams_drying_heat_distortion_temperature",
    "filament_dev_chamber_drying_bed_temperature",
    "filament_dev_chamber_drying_time",
    "filament_dev_drying_softening_temperature",
    "filament_dev_drying_cooling_temperature"
};

DynamicPrintConfig DynamicPrintConfig::full_print_config()
{
	return DynamicPrintConfig((const PrintRegionConfig&)FullPrintConfig::defaults());
}

DynamicPrintConfig::DynamicPrintConfig(const StaticPrintConfig& rhs) : DynamicConfig(rhs, rhs.keys_ref())
{
}

DynamicPrintConfig* DynamicPrintConfig::new_from_defaults_keys(const std::vector<std::string> &keys)
{
    auto *out = new DynamicPrintConfig();
    out->apply_only(FullPrintConfig::defaults(), keys);
    return out;
}

double min_object_distance(const ConfigBase &cfg)
{
    const ConfigOptionEnum<PrinterTechnology> *opt_printer_technology = cfg.option<ConfigOptionEnum<PrinterTechnology>>("printer_technology");
    auto printer_technology = opt_printer_technology ? opt_printer_technology->value : ptUnknown;

    double ret = 0.;

    if (printer_technology == ptSLA)
        ret = 6.;
    else {
        //BBS: duplicate_distance seam to be useless
        constexpr double duplicate_distance = 6.;
        auto ecr_opt = cfg.option<ConfigOptionFloat>("extruder_clearance_radius");
        auto co_opt  = cfg.option<ConfigOptionEnum<PrintSequence>>("print_sequence");

        if (!ecr_opt || !co_opt)
            ret = 0.;
        else {
            // min object distance is max(duplicate_distance, clearance_radius)
            ret = ((co_opt->value == PrintSequence::ByObject) && ecr_opt->value > duplicate_distance) ?
                      ecr_opt->value : duplicate_distance;
        }
    }

    return ret;
}

void DynamicPrintConfig::normalize_fdm(int used_filaments)
{
    if (this->has("extruder")) {
        int extruder = this->option("extruder")->getInt();
        this->erase("extruder");
        if (extruder != 0) {
            if (!this->has("sparse_infill_filament_id") || this->option("sparse_infill_filament_id")->getInt() == 0)
                this->option("sparse_infill_filament_id", true)->setInt(extruder);
            if (!this->has("outer_wall_filament_id") || this->option("outer_wall_filament_id")->getInt() == 0)
                this->option("outer_wall_filament_id", true)->setInt(extruder);
            if (!this->has("inner_wall_filament_id") || this->option("inner_wall_filament_id")->getInt() == 0)
                this->option("inner_wall_filament_id", true)->setInt(extruder);
            if (!this->has("internal_solid_filament_id") || this->option("internal_solid_filament_id")->getInt() == 0)
                this->option("internal_solid_filament_id", true)->setInt(extruder);
            if (!this->has("top_surface_filament_id") || this->option("top_surface_filament_id")->getInt() == 0)
                this->option("top_surface_filament_id", true)->setInt(extruder);
            if (!this->has("bottom_surface_filament_id") || this->option("bottom_surface_filament_id")->getInt() == 0)
                this->option("bottom_surface_filament_id", true)->setInt(extruder);
            // Don't propagate the current extruder to support.
            // For non-soluble supports, the default "0" extruder means to use the active extruder,
            // for soluble supports one certainly does not want to set the extruder to non-soluble.
            // if (!this->has("support_filament"))
            //     this->option("support_filament", true)->setInt(extruder);
            // if (!this->has("support_interface_filament"))
            //     this->option("support_interface_filament", true)->setInt(extruder);
        }
    }

    if (this->has("spiral_mode") && this->opt<ConfigOptionBool>("spiral_mode", true)->value) {
        {
            // this should be actually done only on the spiral layers instead of all
            auto* opt = this->opt<ConfigOptionBools>("retract_when_changing_layer", true);
            opt->values.assign(opt->values.size(), false);  // set all values to false
            // Disable retract on layer change also for filament overrides.
            auto* opt_n = this->opt<ConfigOptionBoolsNullable>("filament_retract_when_changing_layer", true);
            opt_n->values.assign(opt_n->values.size(), false);  // Set all values to false.
        }
        {
            this->opt<ConfigOptionInt>("wall_loops", true)->value       = 1;
            this->opt<ConfigOptionBool>("alternate_extra_wall", true)->value = false;
            this->opt<ConfigOptionInt>("top_shell_layers", true)->value = 0;
            this->opt<ConfigOptionPercent>("sparse_infill_density", true)->value = 0;
        }
    }

    if (auto *opt_gcode_resolution = this->opt<ConfigOptionFloat>("resolution", false); opt_gcode_resolution)
        // Resolution will be above 1um.
        opt_gcode_resolution->value = std::max(opt_gcode_resolution->value, 0.001);

    // BBS
    ConfigOptionBool* ept_opt = this->option<ConfigOptionBool>("enable_prime_tower");
    if (used_filaments > 0 && ept_opt != nullptr) {
        ConfigOptionBool* islh_opt = this->option<ConfigOptionBool>("independent_support_layer_height", true);
        //ConfigOptionBool* alh_opt = this->option<ConfigOptionBool>("adaptive_layer_height");
        ConfigOptionEnum<PrintSequence>* ps_opt = this->option<ConfigOptionEnum<PrintSequence>>("print_sequence");

        ConfigOptionEnum<TimelapseType>* timelapse_opt = this->option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        bool is_smooth_timelapse = timelapse_opt != nullptr && timelapse_opt->value == TimelapseType::tlSmooth;
        if (!is_smooth_timelapse && (used_filaments == 1 || ps_opt->value == PrintSequence::ByObject)) {
            ept_opt->value = false;
        }

        if (ept_opt->value) {
            if (islh_opt)
                islh_opt->value = false;
            //if (alh_opt)
            //    alh_opt->value = false;
        }
        /* BBS: MusangKing - not sure if this is still valid, just comment it out cause "Independent support layer height" is re-opened.
        else {
            if (islh_opt)
                islh_opt->value = true;
        }
        */
    }
}

//BBS:divide normalize_fdm to 2 steps and call them one by one in Print::Apply
void DynamicPrintConfig::normalize_fdm_1()
{
    if (this->has("extruder")) {
        int extruder = this->option("extruder")->getInt();
        this->erase("extruder");
        if (extruder != 0) {
            if (!this->has("sparse_infill_filament_id") || this->option("sparse_infill_filament_id")->getInt() == 0)
                this->option("sparse_infill_filament_id", true)->setInt(extruder);
            if (!this->has("outer_wall_filament_id") || this->option("outer_wall_filament_id")->getInt() == 0)
                this->option("outer_wall_filament_id", true)->setInt(extruder);
            if (!this->has("inner_wall_filament_id") || this->option("inner_wall_filament_id")->getInt() == 0)
                this->option("inner_wall_filament_id", true)->setInt(extruder);
            if (!this->has("internal_solid_filament_id") || this->option("internal_solid_filament_id")->getInt() == 0)
                this->option("internal_solid_filament_id", true)->setInt(extruder);
            if (!this->has("top_surface_filament_id") || this->option("top_surface_filament_id")->getInt() == 0)
                this->option("top_surface_filament_id", true)->setInt(extruder);
            if (!this->has("bottom_surface_filament_id") || this->option("bottom_surface_filament_id")->getInt() == 0)
                this->option("bottom_surface_filament_id", true)->setInt(extruder);
            // Don't propagate the current extruder to support.
            // For non-soluble supports, the default "0" extruder means to use the active extruder,
            // for soluble supports one certainly does not want to set the extruder to non-soluble.
            // if (!this->has("support_filament"))
            //     this->option("support_filament", true)->setInt(extruder);
            // if (!this->has("support_interface_filament"))
            //     this->option("support_interface_filament", true)->setInt(extruder);
        }
    }

    if (this->has("spiral_mode") && this->opt<ConfigOptionBool>("spiral_mode", true)->value) {
        {
            // this should be actually done only on the spiral layers instead of all
            auto* opt = this->opt<ConfigOptionBools>("retract_when_changing_layer", true);
            opt->values.assign(opt->values.size(), false);  // set all values to false
            // Disable retract on layer change also for filament overrides.
            auto* opt_n = this->opt<ConfigOptionBoolsNullable>("filament_retract_when_changing_layer", true);
            opt_n->values.assign(opt_n->values.size(), false);  // Set all values to false.
        }
        {
            this->opt<ConfigOptionInt>("wall_loops", true)->value       = 1;
            this->opt<ConfigOptionBool>("alternate_extra_wall", true)->value = false;
            this->opt<ConfigOptionInt>("top_shell_layers", true)->value = 0;
            this->opt<ConfigOptionPercent>("sparse_infill_density", true)->value = 0;
        }
    }

    if (auto *opt_gcode_resolution = this->opt<ConfigOptionFloat>("resolution", false); opt_gcode_resolution)
        // Resolution will be above 1um.
        opt_gcode_resolution->value = std::max(opt_gcode_resolution->value, 0.001);

    // Multi nozzle diameter: a filament's chosen size applies only while the mode is on and the printer has a nozzle of
    // that size. Otherwise a project saved with the mode off, or for another printer, slices with the printer's
    // nozzle, while a rack built from the chosen sizes (all 0.8, say) keeps them. Print::apply() calls this, so the
    // GUI and the CLI both get it. Based on BambuStudio's guard.
    if (auto *selected = this->option<ConfigOptionStrings>("filament_diameter_map");
        selected != nullptr && !selected->values.empty())
        clear_chosen_nozzle_sizes_not_offered(*this, selected->values);

    return;
}

t_config_option_keys DynamicPrintConfig::normalize_fdm_2(int num_objects, int used_filaments)
{
    t_config_option_keys changed_keys;
    ConfigOptionBool* ept_opt = this->option<ConfigOptionBool>("enable_prime_tower");
    if (used_filaments > 0 && ept_opt != nullptr) {
        ConfigOptionBool* islh_opt = this->option<ConfigOptionBool>("independent_support_layer_height", true);
        //ConfigOptionBool* alh_opt = this->option<ConfigOptionBool>("adaptive_layer_height");
        ConfigOptionEnum<PrintSequence>* ps_opt = this->option<ConfigOptionEnum<PrintSequence>>("print_sequence");

        ConfigOptionEnum<TimelapseType>* timelapse_opt = this->option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        bool is_smooth_timelapse = timelapse_opt != nullptr && timelapse_opt->value == TimelapseType::tlSmooth;

        ConfigOptionBool *enable_wrapping_opt = this->option<ConfigOptionBool>("enable_wrapping_detection");
        bool enable_wrapping = enable_wrapping_opt != nullptr && enable_wrapping_opt->value;

        bool has_mixed_filament = false;
        {
            auto *mixed_opt = this->option<ConfigOptionBools>("filament_is_mixed");
            if (mixed_opt)
                has_mixed_filament = has_any_mixed_filament(mixed_opt->values);
        }
        if (!is_smooth_timelapse && !enable_wrapping
            && (  (used_filaments == 1 && !has_mixed_filament)
                || (ps_opt->value == PrintSequence::ByObject && num_objects > 1))) {
            if (ept_opt->value) {
                ept_opt->value = false;
                changed_keys.push_back("enable_prime_tower");
            }
            //ept_opt->value = false;
        }

        if (ept_opt->value) {
            if (islh_opt) {
                if (islh_opt->value) {
                    islh_opt->value = false;
                    changed_keys.push_back("independent_support_layer_height");
                }
                //islh_opt->value = false;
            }
            //if (alh_opt) {
            //    if (alh_opt->value) {
            //        alh_opt->value = false;
            //        changed_keys.push_back("adaptive_layer_height");
            //    }
            //    //alh_opt->value = false;
            //}
        }
        /* BBS：MusangKing - use "global->support->Independent support layer height" widget to replace previous assignment
        else {
            if (islh_opt) {
                if (!islh_opt->value) {
                    islh_opt->value = true;
                    changed_keys.push_back("independent_support_layer_height");
                }
                //islh_opt->value = true;
            }
        }
        */
    }

    return changed_keys;
}

void  handle_legacy_sla(DynamicPrintConfig &config)
{
    for (std::string corr : {"relative_correction", "material_correction"}) {
        if (config.has(corr)) {
            if (std::string corr_x = corr + "_x"; !config.has(corr_x)) {
                auto* opt = config.opt<ConfigOptionFloat>(corr_x, true);
                opt->value = config.opt<ConfigOptionFloats>(corr)->values[0];
            }

            if (std::string corr_y = corr + "_y"; !config.has(corr_y)) {
                auto* opt = config.opt<ConfigOptionFloat>(corr_y, true);
                opt->value = config.opt<ConfigOptionFloats>(corr)->values[0];
            }

            if (std::string corr_z = corr + "_z"; !config.has(corr_z)) {
                auto* opt = config.opt<ConfigOptionFloat>(corr_z, true);
                opt->value = config.opt<ConfigOptionFloats>(corr)->values[1];
            }
        }
    }
}

// Orca: Special handling for extruder variants
// BBL printers have extruder variants pre-defined in system profiles, however for customized multi-extruder profile,
// we need to set up these parameters automatically, otherwise per-extruder options won't work properly.
static void extend_extruder_variant(DynamicPrintConfig& config, const unsigned int num_extruders)
{
    // 1. Make sure the `extruder_variant_list` is the same length as extruder cnt
    if (!config.has("extruder_variant_list")) {
        config.set_key_value("extruder_variant_list",
                             new ConfigOptionStrings(std::vector<std::string>(num_extruders, "Direct Drive Standard")));
    }
    auto extruder_variant_opt = dynamic_cast<ConfigOptionStrings*>(config.option("extruder_variant_list"));
    assert(extruder_variant_opt != nullptr);
    extruder_variant_opt->resize(num_extruders, extruder_variant_opt); // Use the first option as the default value, so all extruders have the same variant

    // 2. Update `printer_extruder_variant` and `printer_extruder_id` based on `extruder_variant_list`
    auto printer_extruder_id_opt = dynamic_cast<ConfigOptionInts*>(config.option("printer_extruder_id"));
    assert(printer_extruder_id_opt != nullptr);
    printer_extruder_id_opt->values.clear();
    auto printer_extruder_variant_opt = dynamic_cast<ConfigOptionStrings*>(config.option("printer_extruder_variant"));
    assert(printer_extruder_variant_opt != nullptr);
    printer_extruder_variant_opt->values.clear();
    for (int i = 0; i < num_extruders; i++) {
        // `extruder_variant_list` specifies supported variant of each nozzle/extruder,
        // each item is a comma separated list of variants (extruder type + nozzle flow type) this extruder supported
        std::string variant = extruder_variant_opt->get_at(i);
        std::vector<std::string> variants_list;
        boost::split(variants_list, variant, boost::is_any_of(","), boost::token_compress_on);

        if (!variants_list.empty()) {
            printer_extruder_id_opt->values.insert(printer_extruder_id_opt->values.end(), variants_list.size(), i + 1);
            printer_extruder_variant_opt->values.insert(printer_extruder_variant_opt->values.end(), variants_list.begin(), variants_list.end());
        }
    }

    // 3. Size the machine limits to the rebuilt variants, padded with their first value like the other variant keys.
    // They are not extruder option keys, so the resize loop in set_num_extruders skips them.
    const auto &defaults = FullPrintConfig::defaults();
    for (const std::string &key : printer_options_with_variant_2)
        if (auto *opt = config.option<ConfigOptionFloats>(key))
            opt->resize(config.get_parameter_size(key, num_extruders), defaults.option(key));
}

void DynamicPrintConfig::set_num_extruders(unsigned int num_extruders)
{
    extend_extruder_variant(*this, num_extruders);

    const auto &defaults = FullPrintConfig::defaults();
    for (const std::string &key : print_config_def.extruder_option_keys()) {
        if (key == "default_filament_profile")
            // Don't resize this field, as it is presented to the user at the "Dependencies" page of the Printer profile and we don't want to present
            // empty fields there, if not defined by the system profile.
            continue;
        auto *opt = this->option(key, false);
        assert(opt != nullptr);
        assert(opt->is_vector());
        if (opt != nullptr && opt->is_vector()) {
            static_cast<ConfigOptionVectorBase*>(opt)->resize(get_parameter_size(key, num_extruders), defaults.option(key));
        }
    }
}

//BBS: pass map to recording all invalid valies
std::map<std::string, std::string> DynamicPrintConfig::validate(bool under_cli)
{
    // Full print config is initialized from the defaults.
    const ConfigOption *opt = this->option("printer_technology", false);
    auto printer_technology = (opt == nullptr) ? ptFFF : static_cast<PrinterTechnology>(dynamic_cast<const ConfigOptionEnumGeneric*>(opt)->value);
    switch (printer_technology) {
    case ptFFF:
    {
        FullPrintConfig fpc;
        fpc.apply(*this, true);
        // Verify this print options through the FullPrintConfig.
        return Slic3r::validate(fpc, under_cli);
    }
    default:
        //FIXME no validation on SLA data?
        return std::map<std::string, std::string>();
    }
}

std::string DynamicPrintConfig::get_filament_type(std::string &displayed_filament_type, int id)
{
    auto* filament_id = dynamic_cast<const ConfigOptionStrings*>(this->option("filament_id"));
    auto* filament_type = dynamic_cast<const ConfigOptionStrings*>(this->option("filament_type"));
    auto* filament_is_support = dynamic_cast<const ConfigOptionBools*>(this->option("filament_is_support"));

    // get_at() on an empty vector option is undefined behavior (.front() of an empty vector),
    // and e.g. filament_id is never populated on a CLI from-scratch slice - treat an empty
    // option the same as a missing one.
    if (filament_id && filament_id->values.empty())
        filament_id = nullptr;
    if (filament_is_support && filament_is_support->values.empty())
        filament_is_support = nullptr;

    if (!filament_type || filament_type->values.empty())
        return "";

    if (!filament_is_support) {
        if (filament_type) {
            displayed_filament_type = filament_type->get_at(id);
            return filament_type->get_at(id);
        }
        else {
            displayed_filament_type = "";
            return "";
        }
    }
    else {
        bool is_support = filament_is_support ? filament_is_support->get_at(id) : false;
        if (is_support) {
            if (filament_id) {
                if (filament_id->get_at(id) == "GFS00") {
                    displayed_filament_type = "Sup.PLA";
                    return "PLA-S";
                }
                else if (filament_id->get_at(id) == "GFS01") {
                    displayed_filament_type = "Sup.PA";
                    return "PA-S";
                }
                else {
                    if (filament_type->get_at(id) == "PLA") {
                        displayed_filament_type = "Sup.PLA";
                        return "PLA-S";
                    }
                    else if (filament_type->get_at(id) == "PA") {
                        displayed_filament_type = "Sup.PA";
                        return "PA-S";
                    }
                    else {
                        displayed_filament_type = filament_type->get_at(id);
                        return filament_type->get_at(id);
                    }
                }
            }
            else {
                if (filament_type->get_at(id) == "PLA") {
                    displayed_filament_type = "Sup.PLA";
                    return "PLA-S";
                } else if (filament_type->get_at(id) == "PA") {
                    displayed_filament_type = "Sup.PA";
                    return "PA-S";
                } else {
                    displayed_filament_type = filament_type->get_at(id);
                    return filament_type->get_at(id);
                }
            }
        }
        else {
            displayed_filament_type = filament_type->get_at(id);
            return filament_type->get_at(id);
        }
    }
    return "PLA";
}

bool DynamicPrintConfig::is_using_different_extruders()
{
    bool ret = false;

    auto nozzle_diameters_opt = dynamic_cast<const ConfigOptionFloats*>(this->option("nozzle_diameter"));
    if (nozzle_diameters_opt != nullptr) {
        int size = nozzle_diameters_opt->size();
        if (size > 1) {
            auto extruder_type_opt = dynamic_cast<const ConfigOptionEnumsGeneric*>(this->option("extruder_type"));
            auto nozzle_volume_type_opt = dynamic_cast<const ConfigOptionEnumsGeneric*>(this->option("nozzle_volume_type"));
            if (extruder_type_opt && nozzle_volume_type_opt) {
                ExtruderType extruder_type = (ExtruderType)(extruder_type_opt->get_at(0));
                NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(nozzle_volume_type_opt->get_at(0));
                for (int index = 1; index < size; index++)
                {
                    ExtruderType extruder_type_1 = (ExtruderType)(extruder_type_opt->get_at(index));
                    NozzleVolumeType nozzle_volume_type_1 = (NozzleVolumeType)(nozzle_volume_type_opt->get_at(index));
                    if ((extruder_type_1 != extruder_type) || (nozzle_volume_type_1 != nozzle_volume_type)) {
                        ret = true;
                        break;
                    }
                }
            }
        }
    }

    return ret;
}

bool DynamicPrintConfig::has_multi_variant_filament() const
{
    auto variants  = dynamic_cast<const ConfigOptionStrings*>(this->option("filament_extruder_variant"));
    auto diameters = dynamic_cast<const ConfigOptionFloats*>(this->option("filament_diameter"));
    return variants && diameters && variants->size() > diameters->size();
}

bool DynamicPrintConfig::support_different_extruders(int& extruder_count) const
{
    std::set<std::string> variant_set;

    auto nozzle_diameters_opt = dynamic_cast<const ConfigOptionFloats*>(this->option("nozzle_diameter"));
    if (nozzle_diameters_opt != nullptr) {
        int size = nozzle_diameters_opt->size();
        extruder_count = size;
        auto extruder_variant_opt = dynamic_cast<const ConfigOptionStrings*>(this->option("extruder_variant_list"));
        if (extruder_variant_opt != nullptr && !extruder_variant_opt->values.empty()) {
            for (int index = 0; index < size; index++) {
                std::string variant = extruder_variant_opt->get_at(index);
                std::vector<std::string> variants_list;
                boost::split(variants_list, variant, boost::is_any_of(","), boost::token_compress_on);
                if (!variants_list.empty())
                    variant_set.insert(variants_list.begin(), variants_list.end());
            }
        }
    }

    return (variant_set.size() > 1);
}

int DynamicPrintConfig::get_index_for_extruder(int extruder_or_filament_id, std::string id_name, ExtruderType extruder_type, NozzleVolumeType nozzle_volume_type, std::string variant_name, unsigned int stride) const
{
    int ret = -1;

    auto variant_opt = dynamic_cast<const ConfigOptionStrings*>(this->option(variant_name));
    const ConfigOptionInts* id_opt = id_name.empty()?nullptr: dynamic_cast<const ConfigOptionInts*>(this->option(id_name));
    const ConfigOptionStrings* extruder_variant_list_opt = dynamic_cast<const ConfigOptionStrings*>(this->option("extruder_variant_list"));
    auto generated_extruder_id = [extruder_variant_list_opt](int target_index) {
        if (!extruder_variant_list_opt)
            return 0;

        int variant_index = 0;
        for (int extruder_index = 0; extruder_index < int(extruder_variant_list_opt->values.size()); ++extruder_index) {
            std::vector<std::string> variants_list;
            boost::split(variants_list, extruder_variant_list_opt->get_at(extruder_index), boost::is_any_of(","), boost::token_compress_on);
            for (std::string variant : variants_list) {
                boost::trim(variant);
                if (variant.empty())
                    continue;
                if (variant_index == target_index)
                    return extruder_index + 1;
                ++variant_index;
            }
        }
        return 0;
    };

    if (variant_opt != nullptr) {
        int v_size = variant_opt->values.size();
        const bool has_complete_id_map = id_opt && int(id_opt->values.size()) >= v_size;
        // nvtHybrid not supported in presets, switch to nvtStandard to match the preset values
        if (nozzle_volume_type == nvtHybrid)
            nozzle_volume_type = nvtStandard;
        std::string extruder_variant = get_extruder_variant_string(extruder_type, nozzle_volume_type);
        for (int index = 0; index < v_size; index++)
        {
            const std::string variant = variant_opt->get_at(index);
            if (extruder_variant == variant) {
                if (id_opt) {
                    const int id = has_complete_id_map ? id_opt->get_at(index) : generated_extruder_id(index);
                    if (id == extruder_or_filament_id) {
                        ret = index * stride;
                        break;
                    }
                }
                else {
                    ret = index * stride;
                    break;
                }

            }
        }
    }
    return ret;
}

//only used for cli
//update values in single extruder process config to values in multi-extruder process
//limit the new values
int DynamicPrintConfig::update_values_from_single_to_multi(DynamicPrintConfig& multi_config, std::set<std::string>& key_set, std::string id_name, std::string variant_name)
{
    auto print_variant_opt = dynamic_cast<const ConfigOptionStrings*>(multi_config.option(variant_name));
    if (!print_variant_opt) {
        BOOST_LOG_TRIVIAL(error) << boost::format("%1%:%2%, can not get %3% from config")%__FUNCTION__ %__LINE__ % variant_name;
        return -1;
    }
    int variant_count = print_variant_opt->size();

    const ConfigDef  *config_def     = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return -1;
    }
    for (auto& key: key_set)
    {
        const ConfigOptionDef *optdef  = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }
        switch (optdef->type) {
            case coStrings:
            {
                ConfigOptionStrings* src_opt = multi_config.option<ConfigOptionStrings>(key);
                if (src_opt) {
                    ConfigOptionStrings* opt = this->option<ConfigOptionStrings>(key, true);

                    opt->values = src_opt->values;
                }
                break;
            }
            case coInts:
            {
                ConfigOptionInts* src_opt = multi_config.option<ConfigOptionInts>(key);
                if (src_opt) {
                    ConfigOptionInts* opt = this->option<ConfigOptionInts>(key, true);

                    opt->values = src_opt->values;
                }
                break;
            }
            case coFloats:
            {
                ConfigOptionFloats * src_opt = multi_config.option<ConfigOptionFloats>(key);
                if (src_opt) {
                    ConfigOptionFloats * opt = this->option<ConfigOptionFloats>(key, true);

                    assert(variant_count == src_opt->size());
                    opt->resize(variant_count, opt);

                    for (int index = 0; index < variant_count; index++)
                    {
                        //variant_count is the variant column width, src_opt the value array;
                        //they disagree when the source was authored at a different width
                        if (index >= (int)src_opt->values.size())
                            break;
                        if (opt->values[index] > src_opt->values[index])
                            opt->values[index] = src_opt->values[index];
                    }
                }
                break;
            }
            case coFloatsOrPercents:
            {
                ConfigOptionFloatsOrPercents * src_opt = multi_config.option<ConfigOptionFloatsOrPercents>(key);
                if (src_opt) {
                    ConfigOptionFloatsOrPercents * opt = this->option<ConfigOptionFloatsOrPercents>(key, true);

                    assert(variant_count == src_opt->size());
                    opt->resize(variant_count, opt);

                    for (int index = 0; index < variant_count; index++)
                    {
                        if (index >= (int)src_opt->values.size())
                            break;
                        if (opt->values[index].value > src_opt->values[index].value)
                            opt->values[index] = src_opt->values[index];
                    }
                }
                break;
            }
            case coBools:
            {
                ConfigOptionBools * src_opt = multi_config.option<ConfigOptionBools>(key);
                if (src_opt)
                {
                    ConfigOptionBools * opt = this->option<ConfigOptionBools>(key, true);

                    assert(variant_count == src_opt->size());
                    opt->resize(variant_count, opt);
                }

                break;
            }
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }
    }

    return 0;
}

//used for object/region config
//duplicate single to multiple
/*int DynamicPrintConfig::update_values_from_single_to_multi_2(DynamicPrintConfig& multi_config, std::set<std::string>& key_set)
{
    const ConfigDef  *config_def     = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return -1;
    }

    t_config_option_keys keys = this->keys();
    for (auto& key: keys)
    {
        if (key_set.find(key) == key_set.end())
            continue;

        const ConfigOptionDef *optdef  = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }
        switch (optdef->type) {
            case coFloats:
            {
                ConfigOptionFloatsNullable * opt = this->option<ConfigOptionFloatsNullable>(key);
                ConfigOptionFloatsNullable* src_opt = multi_config.option<ConfigOptionFloatsNullable>(key);

                if (src_opt && !opt->is_nil(0))
                    opt->values.resize(src_opt->size(), opt->values[0]);
                break;
            }
            case coFloatsOrPercents:
            {
                ConfigOptionFloatsOrPercentsNullable* opt = this->option<ConfigOptionFloatsOrPercentsNullable>(key);
                ConfigOptionFloatsOrPercentsNullable* src_opt = multi_config.option<ConfigOptionFloatsOrPercentsNullable>(key);

                if (src_opt &&!opt->is_nil(0))
                    opt->values.resize(src_opt->size(), opt->values[0]);
                break;
            }
            case coBools:
            {
                ConfigOptionBoolsNullable* opt = this->option<ConfigOptionBoolsNullable>(key);
                ConfigOptionBoolsNullable* src_opt = multi_config.option<ConfigOptionBoolsNullable>(key);

                if (src_opt &&!opt->is_nil(0))
                    opt->values.resize(src_opt->size(), opt->values[0]);

                break;
            }
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }
    }

    return 0;
}*/

//update global process config for multi variant to multi variant case
//1. skip the key-values not in key_set
//2. update the key-value to the new one, then check whether the old one with the same variant can be used or not
int DynamicPrintConfig::update_values_from_multi_to_multi(DynamicPrintConfig& new_config, std::set<std::string>& key_set, std::string id_name, std::string variant_name, std::vector<std::string>& new_extruder_variants)
{
    int new_extruder_count = new_extruder_variants.size();
    std::vector<int> new_variant_indices(new_extruder_count, -1);

    auto print_variant_opt = dynamic_cast<const ConfigOptionStrings*>(this->option(variant_name));
    auto new_variant_opt = dynamic_cast<const ConfigOptionStrings*>(new_config.option(variant_name));
    auto new_print_id_opt = dynamic_cast<const ConfigOptionInts*>(new_config.option(id_name));
    if (!print_variant_opt || !new_variant_opt || !new_print_id_opt) {
        BOOST_LOG_TRIVIAL(error) << boost::format("%1%:%2%, can not get variant %3%, id %4% from config")%__FUNCTION__ %__LINE__ % variant_name  % id_name;
        return -1;
    }
    int variant_count = print_variant_opt->size(), new_variant_count = new_variant_opt->size();

    std::vector<std::vector<int>> extruder_variant_indices;
    for (int i = 0; i < new_extruder_count; i++)
    {
        std::vector<int> variant_indices;
        for (int j = 0; j < variant_count; j++)
        {
            if (new_extruder_variants[i] == print_variant_opt->values[j]) {
                variant_indices.push_back(j);
            }
        }

        if (variant_indices.empty())
        {
            //can not find any
            variant_indices.resize(variant_count, 0);
            for (int j = 0; j < variant_count; j++)
                variant_indices[j] = j;
        }
        extruder_variant_indices.emplace_back(variant_indices);
    }

    for (int i = 0; i < new_extruder_count; i++)
    {
        for (int j = 0; j < new_variant_count; j++)
        {
            if ((i+1 == new_print_id_opt->values[j]) && (new_extruder_variants[i] == new_variant_opt->values[j])) {
                new_variant_indices[i] = j;
                break;
            }
        }
    }

    const ConfigDef* config_def = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define") % __LINE__;
        return -1;
    }
    for (auto& key : key_set)
    {
        const ConfigOptionDef* optdef = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%") % __LINE__ % key;
            continue;
        }
        switch (optdef->type) {
        case coStrings:
        {
            ConfigOptionStrings* src_opt = new_config.option<ConfigOptionStrings>(key);
            if (src_opt) {
                ConfigOptionStrings* opt = this->option<ConfigOptionStrings>(key, true);

                //assert(variant_count == opt->size());
                opt->values = src_opt->values;
            }
            break;
        }
        case coInts:
        {
            ConfigOptionInts* src_opt = new_config.option<ConfigOptionInts>(key);
            if (src_opt) {
                ConfigOptionInts* opt = this->option<ConfigOptionInts>(key, true);

                //assert(variant_count == opt->size());
                opt->values = src_opt->values;
            }
            break;
        }
        case coFloats:
        {
            ConfigOptionFloats* src_opt = new_config.option<ConfigOptionFloats>(key);
            if (src_opt) {
                ConfigOptionFloats* opt = this->option<ConfigOptionFloats>(key, true);

                std::vector<double> old_values = opt->values;
                int old_count = old_values.size();
                int new_count = src_opt->values.size();

                assert(variant_count == old_count);
                assert(new_variant_count == new_count);
                opt->values = src_opt->values;

                for (int i = 0; i < new_extruder_count; i++)
                {
                    std::vector<int>& variant_indices = extruder_variant_indices[i];
                    int new_variant_index = new_variant_indices[i];
                    if ((new_variant_index == -1) || variant_indices.empty())
                        continue;

                    for(auto idx : variant_indices){
                        assert(idx < old_count);
                        //the counts come from the variant columns, the arrays from the options;
                        //they disagree when a config was authored at a different variant width
                        if (idx >= old_count || new_variant_index >= (int)opt->values.size())
                            continue;
                        if (old_values[idx] < opt->values[new_variant_index])
                            opt->values[new_variant_index] = old_values[idx];
                    }
                }
            }
            break;
        }
        case coFloatsOrPercents:
        {
            ConfigOptionFloatsOrPercents* src_opt = new_config.option<ConfigOptionFloatsOrPercents>(key);
            if (src_opt) {
                ConfigOptionFloatsOrPercents* opt = this->option<ConfigOptionFloatsOrPercents>(key, true);

                std::vector<FloatOrPercent> old_values = opt->values;
                int old_count = old_values.size();
                int new_count = src_opt->values.size();

                assert(variant_count == old_count);
                assert(new_variant_count == new_count);
                opt->values = src_opt->values;

                for (int i = 0; i < new_extruder_count; i++)
                {
                    std::vector<int>& variant_indices = extruder_variant_indices[i];
                    int new_variant_index = new_variant_indices[i];
                    if ((new_variant_index == -1) || variant_indices.empty())
                        continue;

                    for(auto idx : variant_indices){
                        assert(idx < old_count);
                        //the counts come from the variant columns, the arrays from the options;
                        //they disagree when a config was authored at a different variant width
                        if (idx >= old_count || new_variant_index >= (int)opt->values.size())
                            continue;
                        if (old_values[idx] < opt->values[new_variant_index])
                            opt->values[new_variant_index] = old_values[idx];
                    }
                }
            }
            break;
        }
        case coBools:
        {
            ConfigOptionBools* src_opt = new_config.option<ConfigOptionBools>(key);
            if (src_opt) {
                ConfigOptionBools* opt = this->option<ConfigOptionBools>(key, true);

                std::vector<unsigned char> old_values = opt->values;
                int old_count = old_values.size();
                int new_count = src_opt->values.size();

                assert(variant_count == old_count);
                assert(new_variant_count == new_count);
                opt->values = src_opt->values;

                for (int i = 0; i < new_extruder_count; i++)
                {
                    std::vector<int>& variant_indices = extruder_variant_indices[i];
                    int new_variant_index = new_variant_indices[i];
                    if ((new_variant_index == -1) || variant_indices.empty())
                        continue;

                    for(auto idx : variant_indices){
                        assert(idx < old_count);
                        if (idx >= old_count || new_variant_index >= (int)opt->values.size())
                            continue;
                        if (old_values[idx]) //enabled
                            opt->values[new_variant_index] = old_values[idx];
                    }
                }
            }

            break;
        }
        default:
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%") % __LINE__ % key;
            break;
        }
    }

    return 0;
}

int DynamicPrintConfig::update_values_from_multi_to_multi_2(const std::vector<std::string>& src_extruder_variants, const std::vector<std::string>& dst_extruder_variants, const DynamicPrintConfig& dst_config, const std::set<std::string>& key_sets)
{
    const ConfigDef  *config_def     = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return -1;
    }

    auto get_same_variant_indices = [](const std::vector<std::string>& extruder_variants, const std::string& variant){
        std::vector<int> indices;
        for(int i=0;i<extruder_variants.size();++i)
            if(extruder_variants[i] == variant)
                indices.push_back(i);
        return indices;
    };

    std::vector<std::vector<int>> same_variant_indices;
    for(size_t dst_idx =0 ;dst_idx < dst_extruder_variants.size(); ++dst_idx){
        auto& dst_variant = dst_extruder_variants[dst_idx];
        auto indices =get_same_variant_indices(src_extruder_variants, dst_variant);
        same_variant_indices.emplace_back(indices);
    }

    //dst_values below is the destination PRINT preset's per-variant row, sized to its own
    //print_extruder_variant; dst_extruder_variants is the PRINTER's list. They disagree until
    //the print preset is re-selected, so size the row to the variant count before indexing it.
    const size_t dst_variant_count = dst_extruder_variants.size();
    if (dst_variant_count == 0) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: empty destination variant list")%__LINE__;
        return -1;
    }

    t_config_option_keys keys = this->keys();
    for(auto& key : keys){
        if(key_sets.find(key) == key_sets.end())
            continue;
        const ConfigOptionDef* optdef = config_def->get(key);
        if(!optdef){
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }

        switch (optdef->type){
            case coFloats:
            {
                ConfigOptionFloatsNullable* opt = this->option<ConfigOptionFloatsNullable>(key);
                auto src_values = opt->values;
                const auto* dst_opt = dst_config.option<ConfigOptionFloatsNullable>(key);
                if(!dst_opt){
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: %2% missing from destination config")%__LINE__%key;
                    break;
                }
                auto dst_values = dst_opt->values;
                dst_values.resize(dst_variant_count, ConfigOptionFloatsNullable::nil_value());
                for(size_t dst_idx =0; dst_idx < same_variant_indices.size(); ++dst_idx){
                    auto& indices = same_variant_indices[dst_idx];
                    if(indices.empty())
                        continue;
                    bool has_value = false;
                    double target_value = std::numeric_limits<double>::max();
                    for(auto idx : indices){
                        if(idx < (int)opt->values.size() && !opt->is_nil(idx)){
                            has_value = true;
                            target_value = std::min(target_value, src_values[idx]);
                        }
                    }

                    if(has_value)
                        dst_values[dst_idx] = target_value;
                }
                opt->values = dst_values;
                break;
            }
            case coFloatsOrPercents:
            {
                ConfigOptionFloatsOrPercentsNullable* opt = this->option<ConfigOptionFloatsOrPercentsNullable>(key);
                auto src_values = opt->values;
                const auto* dst_opt = dst_config.option<ConfigOptionFloatsOrPercentsNullable>(key);
                if(!dst_opt){
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: %2% missing from destination config")%__LINE__%key;
                    break;
                }
                auto dst_values = dst_opt->values;
                dst_values.resize(dst_variant_count, ConfigOptionFloatsOrPercentsNullable::nil_value());
                for(size_t dst_idx =0; dst_idx < same_variant_indices.size(); ++dst_idx){
                    auto& indices = same_variant_indices[dst_idx];
                    if(indices.empty())
                        continue;
                    bool has_value = false;
                    FloatOrPercent target_value{9999.f, true};
                    for(auto idx : indices){
                        if(idx < (int)opt->values.size() && !opt->is_nil(idx)){
                            has_value = true;
                            target_value = src_values[idx].value < target_value.value ? src_values[idx] : target_value;
                        }
                    }

                    if(has_value)
                        dst_values[dst_idx] = target_value;
                }
                opt->values = dst_values;
                break;
            }
            case coBools:
            {
                ConfigOptionBoolsNullable* opt = this->option<ConfigOptionBoolsNullable>(key);
                auto src_values = opt->values;
                const auto* dst_opt = dst_config.option<ConfigOptionBoolsNullable>(key);
                if(!dst_opt){
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: %2% missing from destination config")%__LINE__%key;
                    break;
                }
                auto dst_values = dst_opt->values;
                dst_values.resize(dst_variant_count, ConfigOptionBoolsNullable::nil_value());
                for(size_t dst_idx =0; dst_idx < same_variant_indices.size(); ++dst_idx){
                    auto indices = same_variant_indices[dst_idx];
                    if(indices.empty())
                        continue;
                    bool has_value = false;
                    bool target_value = false;
                    for(auto idx : indices){
                        if(idx < (int)opt->values.size() && !opt->is_nil(idx)){
                            has_value = true;
                            target_value = src_values[idx];
                            break;
                        }
                    }

                    if(has_value)
                        dst_values[dst_idx] = target_value;
                }

                opt->values = dst_values;
                break;
            }
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }

    }

    return 0;

}

void set_variant_override(ConfigOptionVectorBase &target, const ConfigOptionVectorBase &source,
                          const std::vector<int> &variant_index, int stride)
{
    // A single-value object or region override applies to every nozzle variant.
    std::vector<int> indices = variant_index;
    if (source.size() == 1 && !source.is_nil(0))
        std::fill(indices.begin(), indices.end(), 0);
    target.set_to_index(&source, indices, stride);
}

void normalize_filament_values_to_variants(DynamicPrintConfig &config)
{
    const auto *self_index = config.option<ConfigOptionInts>("filament_self_index");
    if (self_index == nullptr || self_index->empty())
        return;
    const int filament_count = *std::max_element(self_index->values.begin(), self_index->values.end());
    if (filament_count <= 0 || size_t(filament_count) >= self_index->size())
        return;
    // The values are one per filament, without variant strings, or a single value for all of them. The
    // variant strings do not change today's mapping; they are passed so a rule that reads them applies here too.
    const auto *variants = config.option<ConfigOptionStrings>("filament_extruder_variant");
    const std::vector<std::string> variant_list = variants && variants->size() == self_index->size() ? variants->values : std::vector<std::string>();
    std::vector<int> filament_ids(filament_count);
    std::iota(filament_ids.begin(), filament_ids.end(), 1);
    const std::vector<int> from_filaments = map_variant_indices(variant_list, self_index->values, {}, filament_ids);
    const std::vector<int> from_single    = map_variant_indices(variant_list, self_index->values, {}, {});
    for (const std::string &key : filament_options_with_variant) {
        auto *opt = dynamic_cast<ConfigOptionVectorBase *>(config.option(key));
        if (opt == nullptr || (opt->size() != size_t(filament_count) && opt->size() != 1))
            continue;
        const std::vector<int> &variant_index = opt->size() == size_t(filament_count) ? from_filaments : from_single;
        std::unique_ptr<ConfigOption> source(opt->clone());
        // -1 and a single-value source both resolve to the first value through get_at()
        for (size_t variant = 0; variant < self_index->size(); ++variant)
            opt->set_at(source.get(), variant, variant_index[variant]);
    }
}

void ensure_filament_variant_columns(DynamicPrintConfig &config, size_t filament_count)
{
    const auto *columns = config.option<ConfigOptionInts>("filament_self_index");
    // Anything but 1..N is a multi-variant layout, or one that omits a filament.
    if (columns == nullptr || columns->size() != filament_count)
        return;
    for (size_t filament = 0; filament < filament_count; ++filament)
        if (columns->values[filament] != int(filament) + 1)
            return;
    auto *variants = config.option<ConfigOptionStrings>("filament_extruder_variant", true);
    if (variants->size() < filament_count)
        variants->values.resize(filament_count, get_extruder_variant_string(etDirectDrive, nvtStandard));
}

void set_filament_dev_options(DynamicPrintConfig &config, const std::vector<const DynamicPrintConfig *> &filament_configs,
                              const std::set<std::string> &preserve)
{
    auto &counts = config.option<ConfigOptionStrings>("filament_dev_value_count", true)->values;
    for (const std::string &key : filament_dev_options) {
        if (preserve.count(key))
            continue;
        if (std::none_of(filament_configs.begin(), filament_configs.end(), [&key](const DynamicPrintConfig *filament) { return filament->has(key); }))
            continue;
        const ConfigOption *default_value = print_config_def.get(key)->default_value.get();
        auto *dst = static_cast<ConfigOptionVectorBase *>(config.option(key, true));
        dst->clear();
        const std::string prefix = key + ':';
        counts.erase(std::remove_if(counts.begin(), counts.end(), [&](const std::string &entry) {
            return entry.compare(0, prefix.size(), prefix) == 0;
        }), counts.end());
        std::string entry = prefix;
        for (const DynamicPrintConfig *filament : filament_configs) {
            // Device options need at least one value per slot. Treat an empty vector like a
            // missing key so the next filament's first value never shifts into this slot.
            const auto *src = filament->opt<ConfigOptionVectorBase>(key);
            if (!src || src->empty())
                src = static_cast<const ConfigOptionVectorBase *>(default_value);
            dst->append(src);
            if (entry.size() > prefix.size())
                entry += ',';
            entry += std::to_string(src->size());
        }
        if (filament_configs.size() > 1 && dst->size() > filament_configs.size())
            counts.emplace_back(std::move(entry));
    }
    if (counts.empty())
        config.erase("filament_dev_value_count");
}

void resize_mixed_filament_metadata(DynamicPrintConfig &config, size_t old_slot_count, size_t new_slot_count)
{
    auto resize = [old_slot_count, new_slot_count](auto *opt) {
        opt->values.resize(std::min(old_slot_count, opt->values.size()));
        opt->values.resize(new_slot_count);
    };
    resize(config.option<ConfigOptionBools>("filament_is_mixed", true));
    resize(config.option<ConfigOptionStrings>("filament_mixed_components", true));
    resize(config.option<ConfigOptionStrings>("filament_mixed_sublayer_ratios", true));
    resize(config.option<ConfigOptionBools>("filament_mixed_gradient", true));
    resize(config.option<ConfigOptionStrings>("filament_mixed_gradient_range", true));
    resize(config.option<ConfigOptionStrings>("filament_mixed_gradient_curve", true));
    resize(config.option<ConfigOptionBools>("filament_mixed_gradient_per_part", true));
}

void resize_flush_volumes_matrix(DynamicPrintConfig &config, size_t num_filaments, size_t nozzle_nums, size_t to_delete_filament_id,
                                 const ConfigBase *printer_config)
{
    if (to_delete_filament_id == size_t(-1))
        to_delete_filament_id = num_filaments;

    // The old layout is read off the matrix itself: one block per nozzle, each old_filaments^2 cells. A matrix
    // that is not that shape for the multiplier count has no per-nozzle blocks to read, so it is one block.
    const std::vector<double> old_matrix   = config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values;
    std::vector<double>      &multipliers  = config.option<ConfigOptionFloats>("flush_multiplier", true)->values;
    const size_t stored_nozzle_nums        = multipliers.size();
    size_t old_nozzle_nums                 = std::max<size_t>(stored_nozzle_nums, 1);
    size_t old_number_of_filaments         = size_t(std::sqrt(double(old_matrix.size()) / double(old_nozzle_nums)) + EPSILON);
    if (old_number_of_filaments * old_number_of_filaments * old_nozzle_nums != old_matrix.size()) {
        old_nozzle_nums         = 1;
        old_number_of_filaments = static_cast<size_t>(std::sqrt(static_cast<double>(old_matrix.size())) + EPSILON);
    }
    if (multipliers.size() != nozzle_nums) {
        const bool lanes_pick_toolheads = !configured_lane_feeds(printer_config != nullptr ? *printer_config : config).empty();
        multipliers.resize(nozzle_nums, lanes_pick_toolheads && !multipliers.empty() ? multipliers.front() : 1.);
    }

    // The total size alone is not enough: another filament/nozzle split can give the same count
    // (2 filaments x 4 nozzles and 4 x 1 are both 16 values), so the nozzle count must match too.
    if (old_matrix.size() == num_filaments * num_filaments * nozzle_nums && stored_nozzle_nums == nozzle_nums)
        return;

    // Two values per filament: the flush it needs after another filament and before one.
    std::vector<double> &filaments = config.option<ConfigOptionFloats>("flush_volumes_vector", true)->values;
    if (filaments.size() % 2 != 0)
        filaments.pop_back(); // a value without its pair
    while (filaments.size() < 2 * num_filaments) {
        filaments.push_back(filaments.size() > 1 ? filaments[0] : 140.);
        filaments.push_back(filaments.size() > 1 ? filaments[1] : 140.);
    }
    filaments.resize(2 * num_filaments);

    const size_t        old_matrix_size = old_number_of_filaments * old_number_of_filaments;
    const size_t        new_matrix_size = num_filaments * num_filaments;
    std::vector<double> new_matrix(new_matrix_size * nozzle_nums, 0.);
    for (size_t i = 0; i < num_filaments; ++i)
        for (size_t j = 0; j < num_filaments; ++j) {
            const bool   old_pair = i < old_number_of_filaments && j < old_number_of_filaments;
            const size_t old_i    = i >= to_delete_filament_id ? i + 1 : i;
            const size_t old_j    = j >= to_delete_filament_id ? j + 1 : j;
            for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
                double &cell = new_matrix[i * num_filaments + j + new_matrix_size * nozzle_id];
                if (old_pair && nozzle_id < old_nozzle_nums && old_i < old_number_of_filaments && old_j < old_number_of_filaments)
                    cell = old_matrix[old_i * old_number_of_filaments + old_j + old_matrix_size * nozzle_id];
                else
                    cell = i == j ? 0. : filaments[2 * i] + filaments[2 * j + 1];
            }
        }
    config.option<ConfigOptionFloats>("flush_volumes_matrix", true)->values = new_matrix;
}


//used for object/region config
//use the smallest of multiple to single
/*int DynamicPrintConfig::update_values_from_multi_to_single_2(std::set<std::string>& key_set)
{
    const ConfigDef  *config_def     = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return -1;
    }

    t_config_option_keys keys = this->keys();
    for (auto& key: keys)
    {
        if (key_set.find(key) == key_set.end())
            continue;

        const ConfigOptionDef *optdef  = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }
        switch (optdef->type) {
            case coFloats:
            {
                ConfigOptionFloatsNullable* opt = this->option<ConfigOptionFloatsNullable>(key);
                double min = 9999.0;
                bool has_value = false;

                for (int index = 0; index < opt->values.size(); index++)
                {
                    if (!opt->is_nil(index) && (opt->values[index] < min)) {
                        min = opt->values[index];
                        has_value = true;
                    }
                }

                opt->values.erase(opt->values.begin() + 1, opt->values.end());
                if (has_value)
                    opt->values[0] = min;
                break;
            }
            case coFloatsOrPercents:
            {
                ConfigOptionFloatsOrPercentsNullable * opt = this->option<ConfigOptionFloatsOrPercentsNullable>(key);
                FloatOrPercent min{9999.f, true};
                bool has_value = false;

                for (int index = 0; index < opt->values.size(); index++)
                {
                    if (!opt->is_nil(index) && (opt->values[index].value < min.value)) {
                        min = opt->values[index];
                        has_value = true;
                    }
                }

                opt->values.erase(opt->values.begin() + 1, opt->values.end());
                if (has_value)
                    opt->values[0] = min;
                break;
            }
            case coBools:
            {
                ConfigOptionBoolsNullable* opt = this->option<ConfigOptionBoolsNullable>(key);

                bool min, has_value = false;
                for (int index = 0; index < opt->values.size(); index++)
                {
                    if (!opt->is_nil(index)) {
                        min = opt->values[index];
                        has_value = true;
                        break;
                    }
                }

                opt->values.erase(opt->values.begin() + 1, opt->values.end());
                if (has_value)
                    opt->values[0] = min;
                break;
            }
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }
    }

    return 0;
}*/

std::string
DynamicPrintConfig::get_filament_vendor() const
{
    const ConfigOptionStrings* opt = dynamic_cast<const ConfigOptionStrings*> (option("filament_vendor"));
    if (opt && !opt->values.empty())
    {
        return opt->values[0];
    }

    return std::string();
}


std::string
DynamicPrintConfig::get_filament_type() const
{
    const ConfigOptionStrings* opt = dynamic_cast<const ConfigOptionStrings*> (option("filament_type"));
    if (opt && !opt->values.empty())
    {
        return opt->values[0];
    }

    return std::string();
}

int DynamicPrintConfig::get_extruder_nozzle_volume_count(int extruder_count, std::vector<std::vector<NozzleVolumeType>>& nozzle_volume_types) const
{
    int count = extruder_count;
    auto opt_extruder_nozzle_stats = dynamic_cast<const ConfigOptionStrings*>(this->option("extruder_nozzle_stats"));
    nozzle_volume_types.resize(extruder_count, std::vector<NozzleVolumeType>{});
    const bool use_stats = opt_extruder_nozzle_stats && (int(opt_extruder_nozzle_stats->values.size()) == extruder_count);
    if (use_stats) {
        std::vector<std::map<NozzleVolumeType, int>> extruder_nozzle_counts = get_extruder_nozzle_stats(opt_extruder_nozzle_stats->values);
        count = 0;
        for (int i = 0; i < extruder_count; i++)
        {
            count += extruder_nozzle_counts[i].size();
            // std::map iteration order gives the canonical slot order: ascending NozzleVolumeType
            for (auto& iter : extruder_nozzle_counts[i])
                nozzle_volume_types[i].push_back(iter.first);
        }
    }

    // A Hybrid one-tool nozzle rack gets one slot per flow type of the nozzles installed at its rack positions, as the
    // topology lists them, whatever the stats say.
    const auto *opt_tool_flow = dynamic_cast<const ConfigOptionEnumsGeneric*>(this->option("nozzle_volume_type"));
    if (extruder_count == 1 && is_single_ext_multi_nozzle(*this) && opt_tool_flow != nullptr && !opt_tool_flow->values.empty() &&
        NozzleVolumeType(opt_tool_flow->get_at(0)) == nvtHybrid) {
        PrintConfig print_config;
        print_config.apply(*this, true);
        std::set<NozzleVolumeType> held;
        for (const MachineTopology::Nozzle &nozzle : describe_topology(print_config, *this).nozzles)
            if (nozzle.installed && nozzle.flow_type != nvtHybrid)
                held.insert(nozzle.flow_type);
        if (!held.empty()) {
            nozzle_volume_types[0].assign(held.begin(), held.end());
            return int(held.size());
        }
    }

    // Orca: a Hybrid extruder takes one slot per volume type it holds. Until a printer reports its
    // nozzles (a fresh preset selection, an offline session, the CLI, the profile validator) there is
    // no inventory, so fall back to the types its default_nozzle_volume_type slots declare. Leaving
    // the list empty would size every per-variant option of that extruder to zero values.
    const auto *opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(this->option("nozzle_volume_type"));
    if (opt_nozzle_volume_type == nullptr || opt_nozzle_volume_type->values.empty())
        return count;
    for (int i = 0; i < extruder_count; i++) {
        if (!nozzle_volume_types[i].empty() || NozzleVolumeType(opt_nozzle_volume_type->get_at(i)) != nvtHybrid)
            continue;
        std::set<NozzleVolumeType> declared;
        for (NozzleVolumeType type : get_default_nozzle_volume_slots(*this, i))
            if (type != nvtHybrid)
                declared.insert(type);
        if (declared.empty())
            declared.insert(nvtStandard);
        nozzle_volume_types[i].assign(declared.begin(), declared.end());
        // Without stats this extruder already counted as one slot; with stats its empty entry counted none.
        count += int(declared.size()) - (use_stats ? 0 : 1);
    }
    return count;
}

// Orca: BBL system profiles ship full-width print_extruder_id/print_extruder_variant columns, but
// custom multi-extruder printers only ever get the machine-scope columns synthesized for them (see
// extend_extruder_variant); the process scope keeps the length-1 defaults, both in presets and in
// 3mf project configs. Expanding with that degenerate map makes every per-extruder lookup fail, and
// because both keys are themselves in print_options_with_variant, the expansion then latches a
// full-width-but-wrong [1,1,...] map that also defeats the generated_extruder_id fallback in
// get_index_for_extruder. Synthesize the process columns from the printer's extruder_variant_list
// (same token walk as extend_extruder_variant) before expanding.
static void ensure_process_variant_columns(DynamicPrintConfig &config, const DynamicPrintConfig &printer_config)
{
    auto id_opt      = dynamic_cast<ConfigOptionInts *>(config.option("print_extruder_id"));
    auto variant_opt = dynamic_cast<ConfigOptionStrings *>(config.option("print_extruder_variant"));
    auto list_opt    = dynamic_cast<const ConfigOptionStrings *>(printer_config.option("extruder_variant_list"));
    if (!id_opt || !variant_opt || !list_opt)
        return;
    if (id_opt->values.size() != 1 || variant_opt->values.size() != 1)
        return;

    std::vector<int>         ids;
    std::vector<std::string> variants;
    for (int i = 0; i < int(list_opt->values.size()); ++i) {
        std::vector<std::string> tokens;
        boost::split(tokens, list_opt->get_at(i), boost::is_any_of(","), boost::token_compress_on);
        for (std::string &token : tokens) {
            boost::trim(token);
            if (token.empty())
                continue;
            ids.push_back(i + 1);
            variants.push_back(token);
        }
    }
    // A single column is the legitimate single-extruder layout, not a degenerate one.
    if (ids.size() <= 1)
        return;
    id_opt->values      = std::move(ids);
    variant_opt->values = std::move(variants);
}

std::vector<int> DynamicPrintConfig::update_values_to_printer_extruders(DynamicPrintConfig& printer_config, int extruder_count, int extruder_nozzle_volume_count, std::vector<std::vector<NozzleVolumeType>>& nv_types,
    std::set<std::string>& key_set, std::string id_name, std::string variant_name, unsigned int stride, unsigned int extruder_id, NozzleVolumeType filament_nvt)
{
    std::vector<int> variant_index;
    int variant_count = extruder_count;

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", Line %1%: extruder_count %2%, extruder_nozzle_volume_count %3%")%__LINE__ %extruder_count %extruder_nozzle_volume_count;

    auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("extruder_type"));
    auto opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("nozzle_volume_type"));
    if (!opt_extruder_type || !opt_nozzle_volume_type || opt_extruder_type->values.empty() || opt_nozzle_volume_type->values.empty()) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: extruder_type or nozzle_volume_type option not found, skipping")%__LINE__;
        return variant_index;
    }

    if (extruder_id > 0 && extruder_id <= static_cast<unsigned> (extruder_count)) {
        variant_index.resize(1);
        ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(extruder_id - 1));
        NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(extruder_id - 1));

        if (nozzle_volume_type == nvtHybrid) {
            // a mixed-nozzle extruder has no preset column of its own: the filament's concrete
            // volume type selects the slot
            nozzle_volume_type = filament_nvt;
        }
        else if (nozzle_volume_type != filament_nvt) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__
                                    << boost::format(", Line %1%: nozzle_volume_type is %2%,  not equal to filament_nvt %3%") % __LINE__ % nozzle_volume_type % filament_nvt;
        }

        //variant index
        variant_index[0] = get_index_for_extruder(extruder_id, id_name, extruder_type, nozzle_volume_type, variant_name);

        if (variant_index[0] < 0) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: could not found extruder_type %2%, nozzle_volume_type %3%, for filament")
                % __LINE__ % s_keys_names_ExtruderType[extruder_type] % s_keys_names_NozzleVolumeType[nozzle_volume_type];
        }

        variant_count = 1;
    }
    else {
        if (id_name == "print_extruder_id")
            ensure_process_variant_columns(*this, printer_config);
        // Orca: emit the slots first, then size variant_count from what was actually
        // emitted. extruder_nozzle_volume_count only equals the emitted total when every
        // extruder carries per-type stats; an extruder with an empty stats entry combined
        // with a Hybrid extruder would otherwise overrun a table pre-sized from that count.
        for (int e_index = 0; e_index < extruder_count; e_index++)
        {
            ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(e_index));
            NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(e_index));

            // Orca: latch the decision before the inner loop reassigns nozzle_volume_type;
            // re-testing the reassigned value would make every slot after the first reuse
            // the first slot's volume type.
            const bool per_type_slots = extruder_nozzle_volume_count > extruder_count || nozzle_volume_type == nvtHybrid;
            const int nvt_count = per_type_slots ? int(nv_types[e_index].size()) : 1;
            for (int nvt_index = 0; nvt_index < nvt_count; nvt_index++)
            {
                if (per_type_slots)
                    nozzle_volume_type = nv_types[e_index][nvt_index];
                //variant index
                int slot_index = get_index_for_extruder(e_index+1, id_name, extruder_type, nozzle_volume_type, variant_name);
                if (slot_index < 0) {
                    // Orca: This is expected during transient UI states (e.g. popup windows),
                    // fall back to 0 silently.
                    slot_index = 0;
                }
                variant_index.push_back(slot_index);
            }
        }
        variant_count = int(variant_index.size());
    }

    const ConfigDef       *config_def     = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return variant_index;
    }
    for (auto& key: key_set)
    {
        const ConfigOptionDef *optdef  = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }
        // An unset option with an empty default has no value to pick; leave it unset.
        if (const auto *vec = dynamic_cast<const ConfigOptionVectorBase *>(this->option(key)); vec && vec->empty())
            continue;
        switch (optdef->type) {
            case coStrings:
            {
                ConfigOptionStrings * opt = this->option<ConfigOptionStrings>(key);
                if (!opt) continue;
                std::vector<std::string> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coInts:
            {
                ConfigOptionInts * opt = this->option<ConfigOptionInts>(key);
                if (!opt) continue;
                std::vector<int> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coFloats:
            {
                ConfigOptionFloats * opt = this->option<ConfigOptionFloats>(key);
                if (!opt) continue;
                std::vector<double> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coPercents:
            {
                ConfigOptionPercents * opt = this->option<ConfigOptionPercents>(key);
                if (!opt) continue;
                std::vector<double> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coFloatsOrPercents:
            {
                ConfigOptionFloatsOrPercents * opt = this->option<ConfigOptionFloatsOrPercents>(key);
                if (!opt) continue;
                std::vector<FloatOrPercent> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coBools:
            {
                ConfigOptionBools * opt = this->option<ConfigOptionBools>(key);
                if (!opt) continue;
                std::vector<unsigned char> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            case coEnums:
            {
                ConfigOptionEnumsGeneric * opt = this->option<ConfigOptionEnumsGeneric>(key);
                if (!opt) continue;
                std::vector<int> new_values;

                new_values.resize(variant_count * stride);
                for (int e_index = 0; e_index < variant_count; e_index++)
                {
                    for (unsigned int i = 0; i < stride; i++)
                        new_values[e_index*stride + i] = opt->get_at(variant_index[e_index]*stride + i);
                }
                opt->values = new_values;
                break;
            }
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }
    }

    return variant_index;
}

// Regathers a vector option's values through per-slot source indices (one input index per
// output slot). Out-of-range indices keep the first value, matching get_at's fallback.
template<typename OptType, typename ValueType>
static void gather_option_values(const char *caller, const std::string &key, OptType *opt, const std::vector<int> &slot_param_indices)
{
    if (!opt || opt->values.empty()) {
        BOOST_LOG_TRIVIAL(warning) << caller << boost::format(", Line %1%: option %2% not found or empty, skipping")%__LINE__%key;
        return;
    }
    std::vector<ValueType> new_values;
    new_values.reserve(slot_param_indices.size());
    for (int idx : slot_param_indices) {
        if (idx < 0 || static_cast<size_t>(idx) >= opt->values.size()) {
            BOOST_LOG_TRIVIAL(warning) << caller << boost::format(", Line %1%: option %2% slot index %3% out of range, keeping first value")%__LINE__%key%idx;
            new_values.emplace_back(opt->values.front());
        }
        else
            new_values.emplace_back(opt->values[idx]);
    }
    opt->values = std::move(new_values);
}

void DynamicPrintConfig::update_values_to_printer_extruders_for_multiple_filaments(DynamicPrintConfig& printer_config, int extruder_count, int extruder_nozzle_volume_count, std::set<std::string>& key_set, std::string id_name, std::string variant_name)
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", Line %1%: extruder_count %2%, extruder_nozzle_volume_count %3%")%__LINE__ %extruder_count %extruder_nozzle_volume_count;

    {
        auto opt_filament_map = printer_config.option<ConfigOptionInts>("filament_map");
        if (!opt_filament_map) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: filament_map option not found, skipping")%__LINE__;
            return;
        }
        std::vector<int> filament_maps = opt_filament_map->values;
        auto opt_ids = id_name.empty()? nullptr: dynamic_cast<const ConfigOptionInts*>(this->option(id_name));
        // Orca: a map shorter than the filament count must not drop the filaments past its end;
        // they take the first extruder.
        if (opt_ids && !opt_ids->values.empty())
            filament_maps.resize(std::max<size_t>(filament_maps.size(), *std::max_element(opt_ids->values.begin(), opt_ids->values.end())), 1);
        size_t filament_count = filament_maps.size();
        //apply process settings
        auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("extruder_type"));
        auto opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("nozzle_volume_type"));
        if (!opt_extruder_type || !opt_nozzle_volume_type || opt_extruder_type->values.empty() || opt_nozzle_volume_type->values.empty()) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: extruder_type or nozzle_volume_type option not found, skipping")%__LINE__;
            return;
        }

        auto opt_filament_volume_maps = dynamic_cast<const ConfigOptionInts*>(printer_config.option("filament_volume_map"));
        std::vector<int> filament_volume_maps;
        // Orca: honour the per-filament volume map only when a producer sized it to the
        // filament count. The full-config producers (PresetBundle injection, engine
        // write-back) always size it; mis-sized maps (stale project values, CLI runs until
        // the per-filament synthesis lands there) must not distort slot resolution nor be
        // indexed out of bounds.
        if (opt_filament_volume_maps && opt_filament_volume_maps->values.size() == filament_count)
            filament_volume_maps = opt_filament_volume_maps->values;
        std::vector<int> variant_index;

        variant_index.resize(filament_count, -1);

        for (int f_index = 0; f_index < filament_count; f_index++)
        {
            ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(filament_maps[f_index] - 1));
            NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(filament_maps[f_index] - 1));

            if ((extruder_nozzle_volume_count > extruder_count || nozzle_volume_type == nvtHybrid) && (!filament_volume_maps.empty())) {
                nozzle_volume_type = (NozzleVolumeType)(filament_volume_maps[f_index]);
            }

            //variant index
            variant_index[f_index] = get_index_for_extruder(f_index+1, id_name, extruder_type, nozzle_volume_type, variant_name);
            if (variant_index[f_index] < 0) {
                // Orca: a filament need not define every extruder variant (a Direct Drive filament on a
                // Bowden printer), so this is not an invalid state: the filament's first variant is used.
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", Line %1%: could not found extruder_type %2%, nozzle_volume_type %3%, filament_index %4%, extruder index %5%")
                    %__LINE__ %s_keys_names_ExtruderType[extruder_type] % s_keys_names_NozzleVolumeType[nozzle_volume_type] % (f_index+1) %filament_maps[f_index];
                //for some updates happens in a invalid state(caused by popup window)
                //we need to avoid crash
                variant_index[f_index] = 0;
                if (opt_ids) {
                    for (int i = 0; i < opt_ids->values.size(); i++)
                        if (opt_ids->values[i] == (f_index+1)) {
                            variant_index[f_index] = i;
                            break;
                        }
                }
            }
        }

        const ConfigDef       *config_def     = this->def();
        if (!config_def) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
            return;
        }
        bool has_id_key = !id_name.empty() && key_set.count(id_name) > 0;
        for (auto& key: key_set)
        {
            if (has_id_key && key == id_name)
                continue;
            const ConfigOptionDef *optdef  = config_def->get(key);
            if (!optdef) {
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
                continue;
            }
            // An empty option has no first value to fall back on; give it one registered default per filament.
            if (auto *vec = dynamic_cast<ConfigOptionVectorBase*>(this->option(key)); vec && vec->empty() && optdef->default_value)
                vec->resize(filament_count, optdef->default_value.get());

            switch (optdef->type) {
                case coStrings:          gather_option_values<ConfigOptionStrings, std::string>(__FUNCTION__, key, this->option<ConfigOptionStrings>(key), variant_index); break;
                case coInts:             gather_option_values<ConfigOptionInts, int>(__FUNCTION__, key, this->option<ConfigOptionInts>(key), variant_index); break;
                case coFloats:           gather_option_values<ConfigOptionFloats, double>(__FUNCTION__, key, this->option<ConfigOptionFloats>(key), variant_index); break;
                case coPercents:         gather_option_values<ConfigOptionPercents, double>(__FUNCTION__, key, this->option<ConfigOptionPercents>(key), variant_index); break;
                case coFloatsOrPercents: gather_option_values<ConfigOptionFloatsOrPercents, FloatOrPercent>(__FUNCTION__, key, this->option<ConfigOptionFloatsOrPercents>(key), variant_index); break;
                case coBools:            gather_option_values<ConfigOptionBools, unsigned char>(__FUNCTION__, key, this->option<ConfigOptionBools>(key), variant_index); break;
                case coEnums:            gather_option_values<ConfigOptionEnumsGeneric, int>(__FUNCTION__, key, this->option<ConfigOptionEnumsGeneric>(key), variant_index); break;
                default:
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                    break;
            }
        }
        // Orca: also require a non-empty id list; get_at on an empty vector is undefined.
        if (has_id_key && opt_ids && !opt_ids->values.empty()) {
            // remap the id list itself last: the lookups above still need the original ids
            std::vector<int> new_values;
            new_values.resize(filament_count);
            for (int f_index = 0; f_index < filament_count; f_index++) {
                new_values[f_index] = opt_ids->get_at(variant_index[f_index]);
            }
            const_cast<ConfigOptionInts*>(opt_ids)->values = new_values;
        }
    }
}

void DynamicPrintConfig::update_filament_config_values_for_multiple_extruders(DynamicPrintConfig& printer_config,
    const std::unordered_map<int, std::vector<FilamentVariantUse>>& filament_variant_uses,
    int extruder_count, int extruder_nozzle_volume_count,
    std::set<std::string>& key_set, std::string id_name, std::string variant_name,
    std::vector<int>* slot_machine_indices)
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", Line %1%: extruder_count %2%, extruder_nozzle_volume_count %3%")%__LINE__ %extruder_count %extruder_nozzle_volume_count;

    auto opt_filament_map = printer_config.option<ConfigOptionInts>("filament_map");
    if (!opt_filament_map) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: filament_map option not found, skipping")%__LINE__;
        return;
    }
    std::vector<int> filament_maps = opt_filament_map->values;
    size_t filament_count = filament_maps.size();
    auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("extruder_type"));
    auto opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(printer_config.option("nozzle_volume_type"));
    if (!opt_extruder_type || !opt_nozzle_volume_type || opt_extruder_type->values.empty() || opt_nozzle_volume_type->values.empty()) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: extruder_type or nozzle_volume_type option not found, skipping")%__LINE__;
        return;
    }

    auto opt_filament_volume_maps = dynamic_cast<const ConfigOptionInts*>(printer_config.option("filament_volume_map"));
    std::vector<int> filament_volume_maps;
    // Orca: same sizing guard as the single-slot rebuild above — honour the per-filament volume
    // map only when a producer sized it to the filament count.
    if (opt_filament_volume_maps && opt_filament_volume_maps->values.size() == filament_count)
        filament_volume_maps = opt_filament_volume_maps->values;
    auto opt_ids = id_name.empty() ? nullptr : dynamic_cast<const ConfigOptionInts*>(this->option(id_name));

    std::vector<int> slot_param_indices;
    slot_param_indices.reserve(filament_count * 2);
    if (slot_machine_indices) {
        slot_machine_indices->clear();
        slot_machine_indices->reserve(filament_count * 2);
    }

    auto resolve_slot = [&](int f_index, ExtruderType extruder_type, NozzleVolumeType nozzle_volume_type, int extruder_id_1based) {
        int param_index = get_index_for_extruder(f_index + 1, id_name, extruder_type, nozzle_volume_type, variant_name);
        if (param_index < 0) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: could not found extruder_type %2%, nozzle_volume_type %3%, filament_index %4%, extruder index %5%")
                %__LINE__ %s_keys_names_ExtruderType[extruder_type] % s_keys_names_NozzleVolumeType[nozzle_volume_type] % (f_index+1) %extruder_id_1based;
            assert(false);
            //for some updates happens in a invalid state(caused by popup window)
            //we need to avoid crash
            param_index = 0;
            if (opt_ids) {
                for (int i = 0; i < opt_ids->values.size(); i++)
                    if (opt_ids->values[i] == (f_index + 1)) {
                        param_index = i;
                        break;
                    }
            }
        }
        slot_param_indices.push_back(param_index);
        if (slot_machine_indices) {
            // Orca: key each output slot to the machine slot of its own variant (the same
            // derivation the per-filament slot map uses), so the retract-override nil fallback
            // stays aligned when a filament occupies more than one slot.
            int machine_index = printer_config.get_index_for_extruder(extruder_id_1based, "print_extruder_id", extruder_type, nozzle_volume_type, "print_extruder_variant");
            slot_machine_indices->push_back(std::max(machine_index, 0));
        }
    };

    for (int f_index = 0; f_index < static_cast<int>(filament_count); f_index++) {
        auto uses_it = filament_variant_uses.find(f_index);
        if (uses_it != filament_variant_uses.end() && !uses_it->second.empty()) {
            for (const FilamentVariantUse &use : uses_it->second)
                resolve_slot(f_index, use.extruder_type, use.nozzle_volume_type, use.extruder_id + 1);
        }
        else {
            ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(filament_maps[f_index] - 1));
            NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(filament_maps[f_index] - 1));
            if ((extruder_nozzle_volume_count > extruder_count || nozzle_volume_type == nvtHybrid) && !filament_volume_maps.empty())
                nozzle_volume_type = (NozzleVolumeType)(filament_volume_maps[f_index]);
            resolve_slot(f_index, extruder_type, nozzle_volume_type, filament_maps[f_index]);
        }
    }

    const ConfigDef *config_def = this->def();
    if (!config_def) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(", Line %1%: can not find config define")%__LINE__;
        return;
    }
    bool has_id_key = !id_name.empty() && key_set.count(id_name) > 0;
    for (auto &key : key_set) {
        if (has_id_key && key == id_name)
            continue;
        const ConfigOptionDef *optdef = config_def->get(key);
        if (!optdef) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: can not find opt define for %2%")%__LINE__%key;
            continue;
        }
        switch (optdef->type) {
            case coStrings:          gather_option_values<ConfigOptionStrings, std::string>(__FUNCTION__, key, this->option<ConfigOptionStrings>(key), slot_param_indices); break;
            case coInts:             gather_option_values<ConfigOptionInts, int>(__FUNCTION__, key, this->option<ConfigOptionInts>(key), slot_param_indices); break;
            case coFloats:           gather_option_values<ConfigOptionFloats, double>(__FUNCTION__, key, this->option<ConfigOptionFloats>(key), slot_param_indices); break;
            case coPercents:         gather_option_values<ConfigOptionPercents, double>(__FUNCTION__, key, this->option<ConfigOptionPercents>(key), slot_param_indices); break;
            case coFloatsOrPercents: gather_option_values<ConfigOptionFloatsOrPercents, FloatOrPercent>(__FUNCTION__, key, this->option<ConfigOptionFloatsOrPercents>(key), slot_param_indices); break;
            case coBools:            gather_option_values<ConfigOptionBools, unsigned char>(__FUNCTION__, key, this->option<ConfigOptionBools>(key), slot_param_indices); break;
            case coEnums:            gather_option_values<ConfigOptionEnumsGeneric, int>(__FUNCTION__, key, this->option<ConfigOptionEnumsGeneric>(key), slot_param_indices); break;
            default:
                BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(", Line %1%: unsupported option type for %2%")%__LINE__%key;
                break;
        }
    }
    // Orca: also require a non-empty id list; get_at on an empty vector is undefined.
    if (has_id_key && opt_ids && !opt_ids->values.empty()) {
        // remap the id list itself last: the slot resolution above still needs the original ids
        std::vector<int> new_values;
        new_values.reserve(slot_param_indices.size());
        for (int idx : slot_param_indices)
            new_values.push_back(opt_ids->get_at(idx));
        const_cast<ConfigOptionInts*>(opt_ids)->values = std::move(new_values);
    }
}

namespace {
// Options in printer_options_with_variant_2 are stored as (normal,silent) pairs per printer variant.
// Some legacy presets/projects carry a variant list but still store only one pair; normalize to avoid crashes.
static void normalize_stride2_floats(ConfigOptionFloats &opt, size_t expected_size)
{
    auto &v = opt.values;
    if (expected_size == 0) {
        v.clear();
        return;
    }
    if (v.empty()) {
        // Fallback: keep behavior predictable instead of crashing. This should be rare.
        v.resize(expected_size, 0.0);
        return;
    }

    const double first  = v[0];
    const double second = (v.size() >= 2) ? v[1] : first;

    // Ensure we have at least one (normal,silent) pair to replicate.
    if (v.size() < 2) {
        v.resize(2, first);
        v[1] = second;
    }
    // Keep pair alignment if some legacy preset produced odd length.
    if (v.size() % 2 != 0)
        v.push_back(second);

    if (v.size() > expected_size) {
        v.resize(expected_size);
        return;
    }

    const size_t have_variants = v.size() / 2;
    const size_t want_variants = expected_size / 2;
    v.resize(expected_size);
    for (size_t vi = have_variants; vi < want_variants; ++vi) {
        v[vi * 2] = first;
        if (vi * 2 + 1 < v.size())
            v[vi * 2 + 1] = second;
    }
}

static void log_normalize_legacy_vector_size(const char *fn, const std::string &key, int stride, size_t src_size, size_t dest_size, size_t expected_size,
                                            size_t restore_n, int cur_variant_count, int target_variant_count, size_t cur_ids, size_t target_ids,
                                            const ConfigOption *opt_src, const ConfigOption *opt_target)
{
    BOOST_LOG_TRIVIAL(debug) << fn << ": normalizing legacy vector size for key '" << key << "'"
                             << " stride=" << stride << " src_size=" << src_size << " dest_size=" << dest_size << " expected=" << expected_size
                             << " restore_index.size=" << restore_n << " cur_variants=" << cur_variant_count << " target_variants=" << target_variant_count
                             << " cur_ids=" << cur_ids << " target_ids=" << target_ids << " cur_value=" << opt_src->serialize()
                             << " target_value=" << opt_target->serialize();
}
} // namespace

void DynamicPrintConfig::update_non_diff_values_to_base_config(DynamicPrintConfig& new_config, const t_config_option_keys& keys, const std::set<std::string>& different_keys,
    std::string extruder_id_name, std::string extruder_variant_name, std::set<std::string>& key_set1, std::set<std::string>& key_set2)
{
    std::vector<int> cur_extruder_ids, target_extruder_ids, variant_index;
    std::vector<std::string> cur_extruder_variants, target_extruder_variants;

    if (!extruder_id_name.empty()) {
        if (this->option(extruder_id_name))
            cur_extruder_ids = this->option<ConfigOptionInts>(extruder_id_name)->values;
        if (new_config.option(extruder_id_name))
            target_extruder_ids = new_config.option<ConfigOptionInts>(extruder_id_name)->values;
    }
    if (this->option(extruder_variant_name))
        cur_extruder_variants = this->option<ConfigOptionStrings>(extruder_variant_name, true)->values;
    if (new_config.option(extruder_variant_name))
        target_extruder_variants = new_config.option<ConfigOptionStrings>(extruder_variant_name, true)->values;

    int cur_variant_count = cur_extruder_variants.size();
    int target_variant_count = target_extruder_variants.size();

    // A base variant this config does not list (the base gained it after the config was saved, or the
    // config lists none) takes this config's first variant of the same extruder, as a user preset's
    // values do in update_diff_values_to_child_config. Left unmatched, the base's value would silently
    // replace the user's.
    variant_index.resize(target_variant_count, -1);
    if (cur_variant_count == 0) {
        // Defensive: target_variant_count may be 0 if the preset doesn't carry extruder_variant_name.
        // In that case keep variant_index empty and let the downstream size checks produce a useful error.
        if (!variant_index.empty())
            // This config's one value belongs to the extruder of the base's first variant.
            variant_index = map_variant_indices(target_extruder_variants, target_extruder_ids, {},
                                                target_extruder_ids.empty() ? std::vector<int>() : std::vector<int>{target_extruder_ids[0]});
    }
    else if ((cur_extruder_ids.size() > 0) && cur_variant_count != cur_extruder_ids.size()){
        //should not happen
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(" size of %1% = %2%, not equal to size of %3% = %4%")
             %extruder_variant_name %cur_variant_count %extruder_id_name %cur_extruder_ids.size();
    }
    else if ((target_extruder_ids.size() > 0) && target_variant_count != target_extruder_ids.size()){
        //should not happen
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(" size of %1% = %2%, not equal to size of %3% = %4%")
             %extruder_variant_name %target_variant_count %extruder_id_name %target_extruder_ids.size();
    }
    else {
        variant_index = map_variant_indices(target_extruder_variants, target_extruder_ids, cur_extruder_variants, cur_extruder_ids);
    }

    for (auto& opt : keys) {
        ConfigOption *opt_src = this->option(opt);
        const ConfigOption *opt_target = new_config.option(opt);
        if (opt_src && opt_target && (*opt_src != *opt_target)) {
            BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(" change key %1% from old_value %2% to inherit's value %3%")
                    %opt %(opt_src->serialize()) %(opt_target->serialize());
            if (different_keys.find(opt) == different_keys.end()) {
                opt_src->set(opt_target);
            }
            else {
                if (opt_target->is_scalar()
                    || ((key_set1.find(opt) == key_set1.end()) && (key_set2.empty() || (key_set2.find(opt) == key_set2.end())))) {
                    //nothing to do, keep the original one
                }
                else {
                    // Guard: set_with_restore is parent-shaped and would truncate the child's
                    // vector when the child has more extruders than the parent (e.g. an IDEX
                    // preset inheriting from a single-nozzle base). The child's saved value is
                    // authoritative for its own extruder count, so skip the merge for this key.
                    if (cur_variant_count > target_variant_count)
                        continue;

                    // The variant lists are the base's layout itself, which every other value is
                    // carried onto: a variant this config lacks keeps its own name and id.
                    if (opt == extruder_id_name || opt == extruder_variant_name) {
                        opt_src->set(opt_target);
                        continue;
                    }

                    int stride = 1;
                    if (key_set2.find(opt) != key_set2.end())
                        stride = 2;

                    const size_t restore_n     = variant_index.size();
                    const size_t expected_size = restore_n * size_t(stride);

                    if (stride == 2) {
                        // Options in key_set2 are machine limits stored as (normal,silent) pairs per printer variant.
                        if (opt_src->type() != coFloats || opt_target->type() != coFloats)
                            throw ConfigurationError((boost::format("%1%: key '%2%' is expected to be ConfigOptionFloats for stride=2.") % __FUNCTION__ % opt).str());

                        auto *src_f = static_cast<ConfigOptionFloats*>(opt_src);
                        ConfigOptionFloats rhs_tmp(*static_cast<const ConfigOptionFloats*>(opt_target));

                        const size_t src_size  = src_f->values.size();
                        const size_t dest_size = rhs_tmp.values.size();
                        if (src_size != expected_size || dest_size != expected_size)
                            log_normalize_legacy_vector_size(__FUNCTION__, opt, stride, src_size, dest_size, expected_size, restore_n, cur_variant_count,
                                                             target_variant_count, cur_extruder_ids.size(), target_extruder_ids.size(), opt_src, opt_target);

                        // Normalize src in-place so backup_values indexing is safe, normalize rhs via a temporary copy.
                        normalize_stride2_floats(*src_f, expected_size);
                        normalize_stride2_floats(rhs_tmp, expected_size);
                        src_f->set_with_restore(&rhs_tmp, variant_index, stride);
                    } else {
                        ConfigOptionVectorBase* opt_vec_src = static_cast<ConfigOptionVectorBase*>(opt_src);

                        const size_t src_size  = opt_vec_src->size();
                        const size_t dest_size = static_cast<const ConfigOptionVectorBase*>(opt_target)->size();
                        if (src_size != expected_size || dest_size != expected_size)
                            log_normalize_legacy_vector_size(__FUNCTION__, opt, stride, src_size, dest_size, expected_size, restore_n, cur_variant_count,
                                                             target_variant_count, cur_extruder_ids.size(), target_extruder_ids.size(), opt_src, opt_target);

                        if (opt_vec_src->size() != expected_size)
                            opt_vec_src->resize(expected_size, opt_target);

                        // Normalize rhs via a cloned temporary (rhs itself is const).
                        ConfigOptionUniquePtr rhs_owner(opt_target->clone());
                        ConfigOptionVectorBase *rhs_vec = dynamic_cast<ConfigOptionVectorBase*>(rhs_owner.get());
                        if (rhs_vec == nullptr)
                            throw ConfigurationError((boost::format("%1%: key '%2%' is expected to be a vector option.") % __FUNCTION__ % opt).str());
                        if (rhs_vec->size() != expected_size)
                            rhs_vec->resize(expected_size, opt_target);

                        opt_vec_src->set_with_restore(rhs_vec, variant_index, stride);
                    }
                }
            }
        }
    }
    return;
}

void DynamicPrintConfig::update_diff_values_to_child_config(DynamicPrintConfig& new_config, std::string extruder_id_name, std::string extruder_variant_name, std::set<std::string>& key_set1, std::set<std::string>& key_set2)
{
    std::vector<int> cur_extruder_ids, target_extruder_ids, variant_index;
    std::vector<std::string> cur_extruder_variants, target_extruder_variants;

    if (!extruder_id_name.empty()) {
        if (this->option(extruder_id_name))
            cur_extruder_ids = this->option<ConfigOptionInts>(extruder_id_name)->values;
        if (new_config.option(extruder_id_name))
            target_extruder_ids = new_config.option<ConfigOptionInts>(extruder_id_name)->values;
    }
    if (this->option(extruder_variant_name))
        cur_extruder_variants = this->option<ConfigOptionStrings>(extruder_variant_name, true)->values;
    if (new_config.option(extruder_variant_name))
        target_extruder_variants = new_config.option<ConfigOptionStrings>(extruder_variant_name, true)->values;

    int cur_variant_count = cur_extruder_variants.size();
    int target_variant_count = target_extruder_variants.size();

    if (cur_variant_count > 0)
        variant_index.resize(cur_variant_count, -1);
    else
        variant_index.resize(1, 0);

    // A parent variant the child does not list (the parent gained it after the child was saved, or the
    // child lists none) takes the child's first variant of the same extruder, as slicing does.
    // Left unmatched, the parent's value would silently replace the user's.
    if (target_variant_count == 0) {
        // The child's one value belongs to the extruder of the parent's first variant.
        if (cur_variant_count > 0)
            variant_index = map_variant_indices(cur_extruder_variants, cur_extruder_ids, {},
                                                cur_extruder_ids.empty() ? std::vector<int>() : std::vector<int>{cur_extruder_ids[0]});
    }
    else if ((cur_extruder_ids.size() > 0) && cur_variant_count != cur_extruder_ids.size()){
        //should not happen
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(" size of %1% = %2%, not equal to size of %3% = %4%")
             %extruder_variant_name %cur_variant_count %extruder_id_name %cur_extruder_ids.size();
    }
    else if ((target_extruder_ids.size() > 0) && target_variant_count != target_extruder_ids.size()){
        //should not happen
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(" size of %1% = %2%, not equal to size of %3% = %4%")
             %extruder_variant_name %target_variant_count %extruder_id_name %target_extruder_ids.size();
    }
    else if (cur_variant_count > 0) {
        variant_index = map_variant_indices(cur_extruder_variants, cur_extruder_ids, target_extruder_variants, target_extruder_ids);
    }

    const t_config_option_keys &keys = new_config.keys();
    for (auto& opt : keys) {
        if ((opt == extruder_id_name) || (opt == extruder_variant_name))
            continue;
        ConfigOption *opt_src = this->option(opt);
        const ConfigOption *opt_target = new_config.option(opt);
        if (opt_src && opt_target && (*opt_src != *opt_target)) {
            BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(" change key %1% from base_value %2% to child's value %3%")
                    %opt %(opt_src->serialize()) %(opt_target->serialize());
            if (opt_target->is_scalar()
                || ((key_set1.find(opt) == key_set1.end()) && (key_set2.empty() || (key_set2.find(opt) == key_set2.end())))) {
                //nothing to do, keep the original one
                opt_src->set(opt_target);
            }
            else {
                ConfigOptionVectorBase* opt_vec_src = static_cast<ConfigOptionVectorBase*>(opt_src);
                const ConfigOptionVectorBase* opt_vec_dest = static_cast<const ConfigOptionVectorBase*>(opt_target);
                int stride = 1;
                if (key_set2.find(opt) != key_set2.end())
                    stride = 2;
                // set_only_diff() requires the base vector length to equal variant_index.size()*stride, where
                // variant_index is sized from the parent's printer_extruder_variant list (or 1 when it has none).
                // Legacy / multi-extruder / multi-variant presets can violate this in either direction when a key's
                // stored length and the variant-list length were sized inconsistently - e.g. a Snapmaker U1 base
                // (4 nozzles) whose stride-2 machine limits were length-extended to nozzles*2 while its
                // printer_extruder_variant list is empty (variant_index == 1), so base length != variant_index*stride.
                // Rather than throw (which is caught upstream and DELETES the user preset file), fall back to the
                // child's explicit value, which is authoritative for its own extruder/variant layout.
                if (opt_vec_src->size() != variant_index.size() * size_t(stride)) {
                    opt_src->set(opt_target);
                }
                else
                    // An override's nil means "disabled" and is the child's value; every other nil column inherits.
                    opt_vec_src->set_only_diff(opt_vec_dest, variant_index, stride, is_filament_extruder_override_key(opt));
            }
        }
    }
    return;
}

// Multi nozzle diameter: the machine retraction_length belongs to the printer's own nozzle size, while one hotend
// rack carries several sizes. Filament rows without their own filament_retraction_length take the length for the
// size of the nozzle the filament is given. Ported from BambuStudio.
static void apply_multi_nozzle_retraction_length(const DynamicPrintConfig &config, const ConfigOptionFloatsNullable &filament_retraction,
                                                 ConfigOptionFloats &retraction)
{
    const auto *selected = config.option<ConfigOptionStrings>("filament_diameter_map");
    if (selected == nullptr)
        return;
    const auto *self_index = config.option<ConfigOptionInts>("filament_self_index");
    const bool  by_index   = self_index != nullptr && self_index->values.size() == retraction.values.size();
    for (size_t row = 0; row < retraction.values.size() && row < filament_retraction.values.size(); ++row) {
        if (! filament_retraction.is_nil(row))
            continue;
        const int filament_id = by_index ? self_index->values[row] : int(row) + 1;
        if (filament_id < 1 || size_t(filament_id) > selected->values.size())
            continue;
        const std::string &diameter = selected->values[filament_id - 1];
        if (diameter.empty() || diameter.find(';') != std::string::npos)
            continue;
        retraction.values[row] = multi_nozzle_retraction_length(string_to_double_decimal_point(diameter), retraction.values[row]);
    }
}

void compute_filament_override_value(const std::string& opt_key, const ConfigOption *opt_old_machine, const ConfigOption *opt_new_machine, const ConfigOption *opt_new_filament, const DynamicPrintConfig& new_full_config,
    t_config_option_keys& diff_keys, DynamicPrintConfig& filament_overrides, std::vector<int>& f_map_indices)
{
    bool is_nil = opt_new_filament->is_nil();

    // ugly code, for these params, we should ignore the value in filament params
    ConfigOptionBoolsNullable opt_long_retraction_default;
    if (opt_key == "long_retractions_when_cut" && new_full_config.option<ConfigOptionInt>("enable_long_retraction_when_cut")->value != LongRectrationLevel::EnableFilament) {
        auto ptr = dynamic_cast<const ConfigOptionBoolsNullable*>(opt_new_filament);
        for (size_t idx = 0; idx < ptr->values.size(); ++idx)
            opt_long_retraction_default.values.push_back(ptr->nil_value());
        opt_new_filament = &opt_long_retraction_default;
    }

    ConfigOptionFloatsNullable opt_retraction_distance_default;
    if (opt_key == "retraction_distances_when_cut" && new_full_config.option<ConfigOptionInt>("enable_long_retraction_when_cut")->value != LongRectrationLevel::EnableFilament) {
        auto ptr = dynamic_cast<const ConfigOptionFloatsNullable*>(opt_new_filament);
        for (size_t idx = 0; idx < ptr->values.size(); ++idx)
            opt_long_retraction_default.values.push_back(ptr->nil_value());
        opt_new_filament = &opt_retraction_distance_default;
    }

    auto opt_copy = opt_new_machine->clone();
    opt_copy->apply_override(opt_new_filament, f_map_indices);
    if (opt_key == "retraction_length" && multi_nozzle_diameter_mode_enabled(new_full_config)) {
        const auto *filament_retraction = dynamic_cast<const ConfigOptionFloatsNullable *>(opt_new_filament);
        auto       *retraction          = dynamic_cast<ConfigOptionFloats *>(opt_copy);
        if (filament_retraction != nullptr && retraction != nullptr)
            apply_multi_nozzle_retraction_length(new_full_config, *filament_retraction, *retraction);
    }
    bool changed = *opt_old_machine != *opt_copy;

    if (changed) {
        diff_keys.emplace_back(opt_key);
        filament_overrides.set_key_value(opt_key, opt_copy);
    }
    else
        delete opt_copy;
}


void update_static_print_config_from_dynamic(ConfigBase& config, const DynamicPrintConfig& dest_config, std::vector<int> variant_index, std::set<std::string>& key_set1, int stride)
{
    if (variant_index.size() > 0) {
        const t_config_option_keys &keys = dest_config.keys();
        for (auto& opt : keys) {
            ConfigOption *opt_src = config.option(opt);
            const ConfigOption *opt_dest = dest_config.option(opt);
            if (opt_src && opt_dest && (*opt_src != *opt_dest)) {
                if (opt_dest->is_scalar() || (key_set1.find(opt) == key_set1.end()))
                    opt_src->set(opt_dest);
                else {
                    ConfigOptionVectorBase* opt_vec_src = static_cast<ConfigOptionVectorBase*>(opt_src);
                    const ConfigOptionVectorBase* opt_vec_dest = static_cast<const ConfigOptionVectorBase*>(opt_dest);
                    set_variant_override(*opt_vec_src, *opt_vec_dest, variant_index, stride);
                }
            }
        }
    }
    else
        config.apply(dest_config, true);
}

std::map<std::string, std::string> validate_option_ranges(const ConfigBase &config)
{
    std::map<std::string, std::string> error_message;
    for (const std::string &opt_key : config.keys()) {
        const ConfigOption    *opt    = config.optptr(opt_key);
        const ConfigOptionDef *optdef = print_config_def.get(opt_key);
        if (opt == nullptr || optdef == nullptr)
            continue;
        bool out_of_range = false;
        switch (opt->type()) {
        case coFloat:
        case coPercent:
        case coFloatOrPercent:
            out_of_range = !optdef->is_value_valid(static_cast<const ConfigOptionFloat*>(opt)->value);
            break;
        case coFloats:
        case coPercents: {
            // is_value_valid() accepts the NaN a nullable float vector stores for "not set".
            const auto *vec = static_cast<const ConfigOptionVector<double>*>(opt);
            for (size_t i = 0; i < vec->values.size(); ++ i)
                if (!optdef->is_value_valid(vec->values[i])) {
                    out_of_range = true;
                    break;
                }
            break;
        }
        case coFloatsOrPercents: {
            // A nullable FloatOrPercent vector's "not set" is a NaN value, which is_value_valid() accepts.
            const auto *vec = static_cast<const ConfigOptionVector<FloatOrPercent>*>(opt);
            for (size_t i = 0; i < vec->values.size(); ++ i)
                if (!optdef->is_value_valid(vec->values[i].value)) {
                    out_of_range = true;
                    break;
                }
            break;
        }
        case coInt:
            out_of_range = !optdef->is_value_valid(static_cast<const ConfigOptionInt*>(opt)->value);
            break;
        case coInts: {
            // A nullable int vector stores INT_MAX for "not set", which is_value_valid() cannot tell
            // from a real value.
            const auto *vec = static_cast<const ConfigOptionVector<int>*>(opt);
            for (size_t i = 0; i < vec->values.size(); ++ i)
                if (!vec->is_nil(i) && !optdef->is_value_valid(vec->values[i])) {
                    out_of_range = true;
                    break;
                }
            break;
        }
        default:;
        }
        if (out_of_range)
            // TRN %1% is the current value, %2% and %3% the lowest and highest allowed values.
            error_message.emplace(opt_key, Slic3r::format(_u8L("%1% not in range [%2%, %3%]"), opt->serialize(), optdef->min, optdef->max));
    }
    return error_message;
}

//BBS: pass map to recording all invalid valies
//FIXME localize this function.
std::map<std::string, std::string> validate(const FullPrintConfig &cfg, bool under_cli)
{
    std::map<std::string, std::string> error_message;
    // --layer-height
    if (cfg.get_abs_value("layer_height") <= 0) {
        error_message.emplace("layer_height", _u8L("invalid value ") + std::to_string(cfg.get_abs_value("layer_height")));
    }
    else if (fabs(fmod(cfg.get_abs_value("layer_height"), SCALING_FACTOR)) > 1e-4) {
        error_message.emplace("layer_height", _u8L("invalid value ") + std::to_string(cfg.get_abs_value("layer_height")));
    }

    // --first-layer-height
    if (cfg.initial_layer_print_height.value <= 0) {
        error_message.emplace("initial_layer_print_height", _u8L("invalid value ") + std::to_string(cfg.initial_layer_print_height.value));
    }

    // --filament-diameter
    for (double fd : cfg.filament_diameter.values)
        if (fd < 1) {
            error_message.emplace("filament_diameter", _u8L("invalid value ") + cfg.filament_diameter.serialize());
            break;
        }

    // --nozzle-diameter
    for (double nd : cfg.nozzle_diameter.values)
        if (nd < 0.005) {
            error_message.emplace("nozzle_diameter", _u8L("invalid value ") + cfg.nozzle_diameter.serialize());
            break;
        }

    const bool collision_volumes_enabled = has_bed_exclude_volumes(cfg);
    if (cfg.bed_exclude_volume_mode.value != BedExcludeVolumeMode::PerExtruder &&
        !cfg.bed_exclude_volumes.value.empty() &&
        !is_valid_bed_exclude_volumes_string(cfg.bed_exclude_volumes.value, cfg.printable_height.value)) {
        error_message.emplace("bed_exclude_volumes", L("Invalid collision volume definition."));
    }
    if (collision_volumes_enabled && cfg.bed_exclude_volume_mode.value == BedExcludeVolumeMode::ToolheadOffset &&
        cfg.extruder_offset.size() < cfg.nozzle_diameter.size()) {
        error_message.emplace("extruder_offset", L("A nozzle offset is required for every extruder when toolhead-relative collision volumes are enabled."));
    }
    if (collision_volumes_enabled && cfg.bed_exclude_volume_mode.value == BedExcludeVolumeMode::PerExtruder) {
        for (const std::string &entry : cfg.extruder_bed_exclude_volumes.values) {
            if (!is_valid_bed_exclude_volumes_string(entry, cfg.printable_height.value)) {
                error_message.emplace("extruder_bed_exclude_volumes", L("Invalid per-extruder collision volume definition."));
                break;
            }
        }
    }

    // --perimeters
    if (cfg.wall_loops.value < 0) {
        error_message.emplace("wall_loops", _u8L("invalid value ") + std::to_string(cfg.wall_loops.value));
    }

    // --solid-layers
    if (cfg.top_shell_layers < 0) {
        error_message.emplace("top_shell_layers", _u8L("invalid value ") + std::to_string(cfg.top_shell_layers));
    }
    if (cfg.bottom_shell_layers < 0) {
        error_message.emplace("bottom_shell_layers", _u8L("invalid value ") + std::to_string(cfg.bottom_shell_layers));
    }

    if (cfg.use_firmware_retraction.value &&
        cfg.gcode_flavor.value != gcfKlipper &&
        cfg.gcode_flavor.value != gcfSmoothie &&
        cfg.gcode_flavor.value != gcfRepRapSprinter &&
        cfg.gcode_flavor.value != gcfRepRapFirmware &&
        cfg.gcode_flavor.value != gcfMarlinLegacy &&
        cfg.gcode_flavor.value != gcfMarlinFirmware &&
        cfg.gcode_flavor.value != gcfMachinekit &&
        cfg.gcode_flavor.value != gcfRepetier)
        error_message.emplace("use_firmware_retraction","--use-firmware-retraction is only supported by Klipper, Marlin, Smoothie, RepRapFirmware, Repetier and Machinekit firmware");

    if (cfg.use_firmware_retraction.value)
        for (unsigned char wipe : cfg.wipe.values)
             if (wipe)
                error_message.emplace("use_firmware_retraction", "--use-firmware-retraction is not compatible with --wipe");
                
    // --gcode-flavor
    if (! print_config_def.get("gcode_flavor")->has_enum_value(cfg.gcode_flavor.serialize())) {
        error_message.emplace("gcode_flavor", _u8L("invalid value ") + cfg.gcode_flavor.serialize());
    }

    // --fill-pattern
    if (! print_config_def.get("sparse_infill_pattern")->has_enum_value(cfg.sparse_infill_pattern.serialize())) {
        error_message.emplace("sparse_infill_pattern", _u8L("invalid value ") + cfg.sparse_infill_pattern.serialize());
    }

    // --top-fill-pattern
    if (! print_config_def.get("top_surface_pattern")->has_enum_value(cfg.top_surface_pattern.serialize())) {
        error_message.emplace("top_surface_pattern", _u8L("invalid value ") + cfg.top_surface_pattern.serialize());
    }

    // --bottom-fill-pattern
    if (! print_config_def.get("bottom_surface_pattern")->has_enum_value(cfg.bottom_surface_pattern.serialize())) {
        error_message.emplace("bottom_surface_pattern", _u8L("invalid value ") + cfg.bottom_surface_pattern.serialize());
    }

    if (! print_config_def.get("bridge_pattern")->has_enum_value(cfg.bridge_pattern.serialize())) {
        error_message.emplace("bridge_pattern", _u8L("invalid value ") + cfg.bridge_pattern.serialize());
    }
    if (! print_config_def.get("cantilever_bridge_pattern")->has_enum_value(cfg.cantilever_bridge_pattern.serialize())) {
        error_message.emplace("cantilever_bridge_pattern", _u8L("invalid value ") + cfg.cantilever_bridge_pattern.serialize());
    }

    // --soild-fill-pattern
    if (!print_config_def.get("internal_solid_infill_pattern")->has_enum_value(cfg.internal_solid_infill_pattern.serialize())) {
        error_message.emplace("internal_solid_infill_pattern", _u8L("invalid value ") + cfg.internal_solid_infill_pattern.serialize());
    }

    // --skirt-height
    if (cfg.skirt_height < 0) {
        error_message.emplace("skirt_height", _u8L("invalid value ") + std::to_string(cfg.skirt_height));
    }

    // --bridge-flow-ratio
    if (cfg.bridge_flow <= 0) {
        error_message.emplace("bridge_flow", _u8L("invalid value ") + std::to_string(cfg.bridge_flow));
    }
    
    // --internal-bridge-flow-ratio
    if (cfg.internal_bridge_flow <= 0) {
        error_message.emplace("internal_bridge_flow", _u8L("invalid value ") + std::to_string(cfg.internal_bridge_flow));
    }

    // extruder clearance
    if (cfg.extruder_clearance_radius <= 0) {
        error_message.emplace("extruder_clearance_radius", _u8L("invalid value ") + std::to_string(cfg.extruder_clearance_radius));
    }
    if (cfg.extruder_clearance_height_to_rod <= 0) {
        error_message.emplace("extruder_clearance_height_to_rod", _u8L("invalid value ") + std::to_string(cfg.extruder_clearance_height_to_rod));
    }
    if (cfg.extruder_clearance_height_to_lid <= 0) {
        error_message.emplace("extruder_clearance_height_to_lid", _u8L("invalid value ") + std::to_string(cfg.extruder_clearance_height_to_lid));
    }
    if (cfg.nozzle_height <= 0)
        error_message.emplace("nozzle_height", _u8L("invalid value ") + std::to_string(cfg.nozzle_height));

    // --extrusion-multiplier
    for (double em : cfg.filament_flow_ratio.values)
        if (em <= 0) {
            error_message.emplace("filament_flow_ratio", _u8L("invalid value ") + cfg.filament_flow_ratio.serialize());
            break;
        }

    // --spiral-vase
    //for non-cli case, we will popup dialog for spiral mode correction
    if (cfg.spiral_mode && under_cli) {
        // Note that we might want to have more than one perimeter on the bottom
        // solid layers.
        if (cfg.wall_loops != 1) {
            error_message.emplace("wall_loops", _u8L("Invalid value when spiral vase mode is enabled: ") + std::to_string(cfg.wall_loops));
            //return "Can't make more than one perimeter when spiral vase mode is enabled";
            //return "Can't make less than one perimeter when spiral vase mode is enabled";
        }

        if (cfg.sparse_infill_density > 0) {
            error_message.emplace("sparse_infill_density", _u8L("Invalid value when spiral vase mode is enabled: ") + std::to_string(cfg.sparse_infill_density));
            //return "Spiral vase mode can only print hollow objects, so you need to set Fill density to 0";
        }

        if (cfg.top_shell_layers > 0) {
            error_message.emplace("top_shell_layers", _u8L("Invalid value when spiral vase mode is enabled: ") + std::to_string(cfg.top_shell_layers));
            //return "Spiral vase mode is not compatible with top solid layers";
        }

        if (cfg.enable_support ) {
            error_message.emplace("enable_support", _u8L("Invalid value when spiral vase mode is enabled: ") + std::to_string(cfg.enable_support));
            //return "Spiral vase mode is not compatible with support";
        }
        if (cfg.enforce_support_layers > 0) {
            error_message.emplace("enforce_support_layers", _u8L("Invalid value when spiral vase mode is enabled: ") + std::to_string(cfg.enforce_support_layers));
            //return "Spiral vase mode is not compatible with support";
        }
    }

    // extrusion widths
    {
        double max_nozzle_diameter = 0.;
        double min_nozzle_diameter = std::numeric_limits<double>::max();
        for (double dmr : cfg.nozzle_diameter.values)
        {
            max_nozzle_diameter = std::max(max_nozzle_diameter, dmr);
            min_nozzle_diameter = std::min(min_nozzle_diameter, dmr);
        }
        const char *widths[] = {
            "outer_wall_line_width",
            "inner_wall_line_width",
            "sparse_infill_line_width",
            "internal_solid_infill_line_width",
            "bridge_line_width",
            "top_surface_line_width",
            "support_line_width",
            "initial_layer_line_width",
            "skin_infill_line_width",
            "skeleton_infill_line_width"};
        for (size_t i = 0; i < sizeof(widths) / sizeof(widths[i]); ++ i) {
            std::string key(widths[i]);
            double abs_width = cfg.get_abs_value(key, max_nozzle_diameter);
            double allowed_max = (key == "bridge_line_width") ? min_nozzle_diameter : MAX_LINE_WIDTH_MULTIPLIER * max_nozzle_diameter;
            if (abs_width > allowed_max) {
                if (key == "bridge_line_width")
                    error_message.emplace(key, _u8L("Bridge line width must not exceed nozzle diameter: ") + std::to_string(abs_width));
                else
                    error_message.emplace(key, _u8L("too large line width ") + std::to_string(abs_width));
                //return std::string("Too Large line width: ") + key;
            }
        }
    }

    // Out of range validation of numeric values.
    for (const auto &kv : validate_option_ranges(cfg))
        if (error_message.find(kv.first) == error_message.end())
            error_message.emplace(kv.first, kv.second);

    // Mixed-color (混色) parameter validation.
    {
        const auto &is_mixed       = cfg.filament_is_mixed.values;
        const auto &comp_strs      = cfg.filament_mixed_components.values;
        const auto &ratio_strs     = cfg.filament_mixed_sublayer_ratios.values;
        const auto &gradient_flags = cfg.filament_mixed_gradient.values;
        const auto &range_strs     = cfg.filament_mixed_gradient_range.values;
        const auto &curve_strs     = cfg.filament_mixed_gradient_curve.values;

        std::map<std::string, std::string> mixed_errors = validate_mixed_filament_params(
            is_mixed, comp_strs, ratio_strs, gradient_flags,
            range_strs, curve_strs);
        // Multi nozzle diameter: the sizes are only filled in the mode, and all components of a mix must share one.
        const auto mismatch = check_mixed_filament_diameter_consistency(is_mixed, comp_strs, cfg.filament_diameter_map.values);
        if (! mismatch.empty() && mixed_errors.find("filament_mixed_components") == mixed_errors.end())
            mixed_errors.emplace("filament_mixed_components",
                Slic3r::format(_u8L("Mixed filament components must use the same nozzle size when mixed nozzle sizes are on. Invalid slot: %1%"),
                               mismatch.front() + 1));
        for (const auto &kv : mixed_errors)
            if (error_message.find(kv.first) == error_message.end())
                error_message.emplace(kv.first, kv.second);
    }

    // The configuration is valid.
    return error_message;
}

// Declare and initialize static caches of StaticPrintConfig derived classes.
#define PRINT_CONFIG_CACHE_ELEMENT_DEFINITION(r, data, CLASS_NAME) StaticPrintConfig::StaticCache<class Slic3r::CLASS_NAME> BOOST_PP_CAT(CLASS_NAME::s_cache_, CLASS_NAME);
#define PRINT_CONFIG_CACHE_ELEMENT_INITIALIZATION(r, data, CLASS_NAME) Slic3r::CLASS_NAME::initialize_cache();
#define PRINT_CONFIG_CACHE_INITIALIZE(CLASSES_SEQ)     BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CACHE_ELEMENT_DEFINITION, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_SEQ))     int print_config_static_initializer() {         /* For some reason it's important this function doesn't get optimized out, so this should work. */         static volatile int ret = 1;         BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CACHE_ELEMENT_INITIALIZATION, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_SEQ))         return ret;     }
PRINT_CONFIG_CACHE_INITIALIZE((
    PrintObjectConfig, PrintRegionConfig, MachineEnvelopeConfig, GCodeConfig, PrintConfig, FullPrintConfig,
    SLAMaterialConfig, SLAPrintConfig, SLAPrintObjectConfig, SLAPrinterConfig, SLAFullPrintConfig))
static int print_config_static_initialized = print_config_static_initializer();

// The same set() calls ConfigBase::apply_only() makes, without looking every key up by name. Out of line so the
// option list is expanded for this once, not in every file that includes PrintConfig.hpp.
#define PRINT_CONFIG_APPLY_TO_DEFINITION(r, data, CLASS_NAME) \
    bool CLASS_NAME::apply_to(ConfigBase &target) const \
    { \
        auto *dst = dynamic_cast<CLASS_NAME*>(&target); \
        if (dst == nullptr) \
            return false; \
        visit_option_pairs(*dst, *this, [](const char*, ConfigOption &a, const ConfigOption &b) { a.set(&b); return true; }); \
        return true; \
    }
BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_APPLY_TO_DEFINITION, _, (PrintObjectConfig)(PrintRegionConfig)(MachineEnvelopeConfig)(GCodeConfig)
    (SLAMaterialConfig)(SLAPrintConfig)(SLAPrintObjectConfig)(SLAPrinterConfig))
#undef PRINT_CONFIG_APPLY_TO_DEFINITION

//BBS: remove unused command currently
CLIActionsConfigDef::CLIActionsConfigDef()
{
    ConfigOptionDef* def;

    // Actions:
    /*def = this->add("export_obj", coBool);
    def->label = L("Export OBJ");
    def->tooltip = L("Export the models as OBJ.");
    def->set_default_value(new ConfigOptionBool(false));*/

/*
    def = this->add("export_svg", coBool);
    def->label = L("Export SVG");
    def->tooltip = L("Slice the model and export solid slices as SVG.");
    def->set_default_value(new ConfigOptionBool(false));
*/

    /*def = this->add("export_sla", coBool);
    def->label = L("Export SLA");
    def->tooltip = L("Slice the model and export SLA printing layers as PNG.");
    def->cli = "export-sla|sla";
    def->set_default_value(new ConfigOptionBool(false));*/

    def = this->add("export_3mf", coString);
    def->label = L("Export 3MF");
    def->tooltip = L("This exports the project as a 3MF file.");
    def->cli_params = "filename.3mf";
    def->set_default_value(new ConfigOptionString("output.3mf"));

    def = this->add("export_slicedata", coString);
    def->label = L("Export slicing data");
    def->tooltip = L("Export slicing data to a folder");
    def->cli_params = "slicing_data_directory";
    def->set_default_value(new ConfigOptionString("cached_data"));

    def = this->add("load_slicedata", coStrings);
    def->label = L("Load slicing data");
    def->tooltip = L("Load cached slicing data from directory.");
    def->cli_params = "slicing_data_directory";
    def->set_default_value(new ConfigOptionString("cached_data"));

    /*def = this->add("export_amf", coBool);
    def->label = L("Export AMF");
    def->tooltip = L("Export the models as AMF.");
    def->set_default_value(new ConfigOptionBool(false));*/

    def = this->add("export_stl", coBool);
    def->label = L("Export STL");
    def->tooltip = L("Export the objects as single STL.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_stls", coString);
    def->label = L("Export multiple STLs");
    def->tooltip = L("Export the objects as multiple STLs to directory.");
    def->set_default_value(new ConfigOptionString("stl_path"));

    /*def = this->add("export_gcode", coBool);
    def->label = L("Export G-code");
    def->tooltip = L("Slice the model and export toolpaths as G-code.");
    def->cli = "export-gcode|gcode|g";
    def->set_default_value(new ConfigOptionBool(false));*/

    /*def = this->add("gcodeviewer", coBool);
    // BBS: remove _L()
    def->label = L("G-code viewer");
    def->tooltip = L("Visualize an already sliced and saved G-code.");
    def->cli = "gcodeviewer";
    def->set_default_value(new ConfigOptionBool(false));*/

    def = this->add("slice", coInt);
    def->label = L("Slice");
    def->tooltip = L("Slice the plates: 0-all plates, i-plate i, others-invalid");
    def->cli = "slice";
    def->cli_params = "option";
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("help", coBool);
    def->label = L("Help");
    def->tooltip = L("This shows command help.");
    def->cli = "help|h";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("uptodate", coBool);
    def->label = L("UpToDate");
    def->tooltip = L("Update the config values of 3MF to latest.");
    def->cli = "uptodate";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("load_defaultfila", coBool);
    def->label = L("Load default filaments");
    def->tooltip = L("Load first filament as default for those not loaded.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("min_save", coBool);
    def->label = L("Minimum save");
    def->tooltip = L("Export 3MF with minimum size.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("mtcpp", coInt);
    def->label = L("mtcpp");
    def->tooltip = L("max triangle count per plate for slicing");
    def->cli = "mtcpp";
    def->cli_params = "count";
    def->set_default_value(new ConfigOptionInt(1000000));

    def = this->add("mstpp", coInt);
    def->label = L("mstpp");
    def->tooltip = L("max slicing time per plate in seconds");
    def->cli = "mstpp";
    def->cli_params = "time";
    def->set_default_value(new ConfigOptionInt(300));

    // must define new params here, otherwise comamnd param check will fail
    def = this->add("no_check", coBool);
    def->label = L("No check");
    def->tooltip = L("Do not run any validity checks, such as G-code path conflicts check.");
    def->set_default_value(new ConfigOptionBool(false));

    // --strict turns the non-critical slicing warnings the CLI otherwise only logs into a
    // failed run, and records strict_mode in result.json so consumers can tell the modes apart.
    def = this->add("strict", coBool);
    def->label = L("Strict mode");
    def->tooltip = L("Exit non-zero when slicing raises a non-critical warning that is "
                     "otherwise only logged, such as a model that needs support while "
                     "support is disabled. Use this in CI or scripted pipelines that should "
                     "never ship a subtly broken slice. Each such warning is also listed "
                     "with a stable class in the `warnings` array of result.json, which is "
                     "written on Linux only. Cannot be combined with --no-check, which skips "
                     "the support check.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("normative_check", coBool);
    def->label = L("Normative check");
    def->tooltip = L("Check the normative items.");
    def->set_default_value(new ConfigOptionBool(true));

    /*def = this->add("help_fff", coBool);
    def->label = L("Help (FFF options)");
    def->tooltip = L("Show the full list of print/G-code configuration options.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("help_sla", coBool);
    def->label = L("Help (SLA options)");
    def->tooltip = L("Show the full list of SLA print configuration options.");
    def->set_default_value(new ConfigOptionBool(false));*/

    def = this->add("info", coBool);
    def->label = L("Output Model Info");
    def->tooltip = L("This outputs the model\u2019s information.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("inspect_mesh", coBool);
    def->label = L("Inspect mesh (JSON to stdout)");
    def->tooltip = L("Print a JSON summary of each loaded object to stdout, then exit: its bounding boxes and the "
                     "convex hull faces it can be laid on, with their normals, areas and centers. These are the faces "
                     "the --ground-* options choose from. Machine-readable alternative to --info.");
    def->set_default_value(new ConfigOptionBool(false));

    // --inspect-paint \u2014 dump the per-facet enforcer/blocker/extruder/fuzzy
    // paint state stored on the loaded model (supports, seam, MMU color,
    // fuzzy-skin) as JSON. Read-only; lets CI / scripted / AI tooling
    // reason about existing paint on a .3mf without loading the GUI.
    def = this->add("inspect_paint", coBool);
    def->label = L("Inspect paint (JSON to stdout)");
    def->tooltip = L("Print a structured JSON summary of every painted layer "
                     "(supports, seam, MMU color, fuzzy-skin) already stored on "
                     "the loaded model \u2014 per-state facet count, surface area, "
                     "and mesh-local bounding box \u2014 then exit. Machine-readable "
                     "alternative to opening the paint gizmos in the GUI.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("export_settings", coString);
    def->label = L("Export Settings");
    def->tooltip = L("This exports settings to a file. Use - to write them to stdout.");
    def->cli_params = "settings.json";
    def->set_default_value(new ConfigOptionString("output.json"));

    def = this->add("pipe", coString);
    def->label = L("Send progress to pipe");
    def->tooltip = L("Send progress to pipe.");
    def->cli_params = "pipename";
    def->set_default_value(new ConfigOptionString());
}

//BBS: remove unused command currently
CLITransformConfigDef::CLITransformConfigDef()
{
    ConfigOptionDef* def;

    // Transform options:
    /*def = this->add("align_xy", coPoint);
    def->label = L("Align XY");
    def->tooltip = L("Align the model to the given point.");
    def->set_default_value(new ConfigOptionPoint(Vec2d(100,100)));

    def = this->add("cut", coFloat);
    def->label = L("Cut");
    def->tooltip = L("Cut model at the given Z.");
    def->set_default_value(new ConfigOptionFloat(0));*/

/*
    def = this->add("cut_grid", coFloat);
    def->label = L("Cut");
    def->tooltip = L("Cut model in the XY plane into tiles of the specified max size.");
    def->set_default_value(new ConfigOptionPoint());

    def = this->add("cut_x", coFloat);
    def->label = L("Cut");
    def->tooltip = L("Cut model at the given X.");
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("cut_y", coFloat);
    def->label = L("Cut");
    def->tooltip = L("Cut model at the given Y.");
    def->set_default_value(new ConfigOptionFloat(0));
*/

    /*def = this->add("center", coPoint);
    def->label = L("Center");
    def->tooltip = L("Center the print around the given center.");
    def->set_default_value(new ConfigOptionPoint(Vec2d(100,100)));*/

    def = this->add("arrange", coInt);
    def->label = L("Arrange Options");
    def->tooltip = L("Arrange options: 0-disable, 1-enable, others-auto");
    def->cli_params = "option";
    //def->cli = "arrange|a";
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("repetitions", coInt);
    def->label = L("Repetition count");
    def->tooltip = L("Repetition count of the whole model.");
    def->cli_params = "count";
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("ensure_on_bed", coBool);
    def->label = L("Ensure on bed");
    def->tooltip = L("Lift the object above the bed when it is partially below. Disabled by default.");
    def->set_default_value(new ConfigOptionBool(false));

    /*def = this->add("copy", coInt);
    def->label = L("Copy");
    def->tooltip =L("Duplicate copies of model.");
    def->min = 1;
    def->set_default_value(new ConfigOptionInt(1));*/

    /*def = this->add("duplicate_grid", coPoint);
    def->label = L("Duplicate by grid");
    def->tooltip = L("Multiply copies by creating a grid.");*/

    def = this->add("assemble", coBool);
    def->label = L("Assemble");
    def->tooltip = L("Arrange the supplied models in a plate and merge them in a single model in order to perform actions once.");
    //def->cli = "merge|m";
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("convert_unit", coBool);
    def->label = L("Convert Unit");
    def->tooltip = L("Convert the units of model.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("orient", coInt);
    def->label = L("Orient Options");
    def->tooltip = L("Orient options: 0-disable, 1-enable, others-auto");
    //def->cli = "orient|o";
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("repair", coBool);
    def->label = L("Repair");
    def->tooltip = L("Repair the meshes of the models as Fix Model does: close holes and cracks, orient them outward and "
                     "remove self-intersections.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("rotate", coFloat);
    def->label = L("Rotate");
    def->tooltip = L("Rotation angle around the Z axis in degrees.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("rotate_x", coFloat);
    def->label = L("Rotate around X");
    def->tooltip = L("Rotation angle around the X axis in degrees.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->set_default_value(new ConfigOptionFloat(0));

    def = this->add("rotate_y", coFloat);
    def->label = L("Rotate around Y");
    def->tooltip = L("Rotation angle around the Y axis in degrees.");
    def->sidetext = u8"°";	// degrees, don't need translation
    def->set_default_value(new ConfigOptionFloat(0));

    // The --ground-* options choose from the faces the "Lay on Face" gizmo offers. Like the other
    // transforms they run in command-line order, so they see the rotations given before them.
    def = this->add("ground_largest_face", coBool);
    def->label = L("Ground largest face");
    def->tooltip = L("Lay each object on the largest face of its convex hull and drop it onto the bed. Of equally large "
                     "faces, the one already facing down is kept. Objects without a face large enough to rest on are left "
                     "as they are. Transforms run in command-line order, so rotations given before this option are respected. "
                     "--orient 1 runs after all transforms and replaces the orientation.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("ground_face_normal", coString);
    def->label = L("Ground face by normal");
    def->tooltip = L("Lay each object on the convex hull face whose outward normal is closest to the direction NX,NY,NZ "
                     "and drop it onto the bed. The direction is in object coordinates, which include the rotations given "
                     "before this option and match the plate axes unless the input file rotates the object. For example, "
                     "1,0,0 stands the object on its +X side. --orient 1 runs after all transforms and replaces the orientation.");
    def->cli_params = "NX,NY,NZ";
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("ground_face_point", coString);
    def->label = L("Ground face at point");
    def->tooltip = L("Lay each object on the convex hull face that contains the point X,Y,Z and drop it onto the bed. "
                     "The point is in object coordinates, which include the rotations given before this option; "
                     "--inspect-mesh reports face centers in them. Objects without such a face are left as they are, and "
                     "the run fails if no object has one. --orient 1 runs after all transforms and replaces the orientation.");
    def->cli_params = "X,Y,Z";
    def->set_default_value(new ConfigOptionString(""));

    def = this->add("scale", coFloat);
    def->label = L("Scale");
    def->tooltip = L("Scale the model by a float factor.");
    def->cli_params = "factor";
    def->set_default_value(new ConfigOptionFloat(1.f));

    /*def = this->add("split", coBool);
    def->label = L("Split");
    def->tooltip = L("Detect unconnected parts in the given models and split them into separate objects.");

    def = this->add("scale_to_fit", coPoint3);
    def->label = L("Scale to Fit");
    def->tooltip = L("Scale to fit the given volume.");
    def->set_default_value(new ConfigOptionPoint3(Vec3d(0,0,0)));*/
}

CLIMiscConfigDef::CLIMiscConfigDef()
{
    ConfigOptionDef* def;

    /*def = this->add("ignore_nonexistent_config", coBool);
    def->label = L("Ignore non-existent config files");
    def->tooltip = L("Do not fail if a file supplied to --load does not exist.");

    def = this->add("config_compatibility", coEnum);
    def->label = L("Forward-compatibility rule when loading configurations from config files and project files (3MF, AMF).");
    def->tooltip = L("This version of OrcaSlicer may not understand configurations produced by the newest OrcaSlicer versions. "
                     "For example, newer OrcaSlicer may extend the list of supported firmware flavors. One may decide to "
                     "bail out or to substitute an unknown value with a default silently or verbosely.");
    def->enum_keys_map = &ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>::get_enum_values();
    def->enum_values.push_back("disable");
    def->enum_values.push_back("enable");
    def->enum_values.push_back("enable_silent");
    def->enum_labels.push_back(L("Bail out on unknown configuration values"));
    def->enum_labels.push_back(L("Enable reading unknown configuration values by verbosely substituting them with defaults."));
    def->enum_labels.push_back(L("Enable reading unknown configuration values by silently substituting them with defaults."));
    def->set_default_value(new ConfigOptionEnum<ForwardCompatibilitySubstitutionRule>(ForwardCompatibilitySubstitutionRule::Enable));*/

    /*def = this->add("load", coStrings);
    def->label = L("Load config file");
    def->tooltip = L("Load configuration from the specified file. It can be used more than once to load options from multiple files.");*/

    def = this->add("load_settings", coStrings);
    def->label = L("Load General Settings");
    def->tooltip = L("Load process/machine settings from the specified file.");
    def->cli_params = "\"setting1.json;setting2.json\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("load_filaments", coStrings);
    def->label = L("Load Filament Settings");
    def->tooltip = L("Load filament settings from the specified file list.");
    def->cli_params = "\"filament1.json;filament2.json;...\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("skip_objects", coInts);
    def->label = L("Skip Objects");
    def->tooltip = L("Skip some objects in this print.");
    def->cli_params = "\"3,5,10,77\"";
    def->set_default_value(new ConfigOptionInts());

    def = this->add("clone_objects", coInts);
    def->label = L("Clone Objects");
    def->tooltip = L("Clone objects in the load list.");
    def->cli_params = "\"1,3,1,10\"";
    def->set_default_value(new ConfigOptionInts());

    def = this->add("uptodate_settings", coStrings);
    def->label = L("Load uptodate process/machine settings when using uptodate");
    def->tooltip = L("load up-to-date process/machine settings from the specified file when using up-to-date");
    def->cli_params = "\"setting1.json;setting2.json\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("uptodate_filaments", coStrings);
    def->label = L("Load uptodate filament settings when using uptodate");
    def->tooltip = L("Load uptodate filament settings from the specified file when using uptodate.");
    def->cli_params = "\"filament1.json;filament2.json;...\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("downward_check", coBool);
    def->label = L("Downward machines check");
    def->tooltip = L("If enabled, check whether current machine downward compatible with the machines in the list.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("downward_settings", coStrings);
    def->label = L("Downward machines settings");
    def->tooltip = L("The machine settings list needs to do downward checking.");
    def->cli_params = "\"machine1.json;machine2.json;...\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("load_assemble_list", coString);
    def->label = L("Load assemble list");
    def->tooltip = L("Load assemble object list from config file.");
    def->cli_params = "assemble_list.json";
    def->set_default_value(new ConfigOptionString());

    /*def = this->add("output", coString);
    def->label = L("Output File");
    def->tooltip = L("The file where the output will be written (if not specified, it will be based on the input file).");
    def->cli = "output|o";

    def = this->add("single_instance", coBool);
    def->label = L("Single instance mode");
    def->tooltip = L("If enabled, the command line arguments are sent to an existing instance of GUI OrcaSlicer, "
                     "or an existing OrcaSlicer window is activated. "
                     "Overrides the \"single_instance\" configuration value from application preferences.");*/

/*
    def = this->add("autosave", coString);
    def->label = L("Autosave");
    def->tooltip = L("Automatically export current configuration to the specified file.");
*/

    def = this->add("datadir", coString);
    def->label = L("Data directory");
    def->tooltip = L("Load and store settings at the given directory. This is useful for maintaining different profiles or including configurations from a network storage.");


    def = this->add("mcp", coBool);
    def->label = L("MCP server");
    def->tooltip = L("Start the MCP server for AI agents on 127.0.0.1 for this run, whatever the preference says.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("mcp_port", coInt);
    def->label = L("MCP server port");
    def->tooltip = L("Start the MCP server for this run on this port, as --mcp does. 0 takes the port from the preference, or 13619.");
    def->cli_params = "port";
    def->min = 0;
    def->max = 65535;
    def->set_default_value(new ConfigOptionInt(0));

    def = this->add("mcp_stdio", coBool);
    def->label = L("MCP stdio bridge");
    def->tooltip = L("Act as an MCP server on standard input and output for clients that cannot use HTTP, forwarding to the running OrcaSlicer (started with --mcp when none answers).");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("run", coString);
    def->label = L("Run a replay or script");
    def->tooltip = L("Run a replay (.json) or a Python script (.py) once the GUI is ready, then exit: 0 when it passed or finished, 1 when a step failed or the script did not finish, 2 when the file is invalid or cannot be read.");
    def->cli_params = "file";
    def->set_default_value(new ConfigOptionString());

    def = this->add("unrestricted_scripts", coBool);
    def->label = L("Unrestricted Python scripts");
    def->tooltip = L("Let Python scripts bypass the permission checks for this run, whatever the preference says.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("cad", coBool);
    def->label = L("Design tab");
    def->tooltip = L("Show the Design tab and offer its commands for this run, whatever the CAD feature preference says.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("outputdir", coString);
    def->label = L("Output directory");
    def->tooltip = L("This is the output directory for exported files. With --run, it is where the run's files go: a replay's result.json and screenshots, and the files saved without a path.");
    def->cli_params = "dir";
    def->set_default_value(new ConfigOptionString());

    def = this->add("export_statistics", coBool);
    def->label = L("Export statistics");
    def->tooltip = L("Write the statistics of each sliced plate as JSON, as plate_N.statistics.json next to its G-code in the output "
                     "directory and inside the 3MF of --export-3mf: print time, filament and feature totals, and the same per layer "
                     "and per object.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("debug", coInt);
    def->label = L("Debug level");
    def->tooltip = L("Sets debug logging level. 0:fatal, 1:error, 2:warning, 3:info, 4:debug, 5:trace\n");
    def->min = 0;
    def->cli_params = "level";
    def->set_default_value(new ConfigOptionInt(1));

    def = this->add("logfile", coString);
    def->label = L("Log file");
    def->tooltip = L("Redirects debug logging to file.\n");
    def->cli_params = "file";
    def->set_default_value(new ConfigOptionString());

    def = this->add("enable_timelapse", coBool);
    def->label = L("Enable timelapse for print");
    def->tooltip = L("If enabled, this slicing will be considered using timelapse.");
    def->set_default_value(new ConfigOptionBool(false));

#if (defined(_MSC_VER) || defined(__MINGW32__)) && defined(SLIC3R_GUI)
    /*def = this->add("sw_renderer", coBool);
    def->label = L("Render with a software renderer");
    def->tooltip = L("Render with a software renderer. The bundled MESA software renderer is loaded instead of the default OpenGL driver.");
    def->min = 0;*/
#endif /* _MSC_VER */

    def = this->add("load_custom_gcodes", coString);
    def->label = L("Load custom G-code");
    def->tooltip = L("Load custom G-code from json.");
    def->cli_params = "custom_gcode_toolchange.json";
    def->set_default_value(new ConfigOptionString());

    def = this->add("load_filament_ids", coInts);
    def->label = L("Load filament IDs");
    def->tooltip = L("Load filament IDs for each object.");
    def->cli_params = "\"1,2,3,1\"";
    def->set_default_value(new ConfigOptionInts());

    def = this->add("allow_multicolor_oneplate", coBool);
    def->label = L("Allow multiple colors on one plate");
    def->tooltip = L("If enabled, Arrange will allow multiple colors on one plate.");
    def->set_default_value(new ConfigOptionBool(true));

    def = this->add("allow_rotations", coBool);
    def->label = L("Allow rotation when arranging");
    def->tooltip = L("If enabled, Arrange will allow rotation when placing objects.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("align_to_y_axis", coBool);
    def->label = L("Align to Y axis when arranging");
    def->tooltip = L("If enabled, Arrange will turn each object so its long side runs along the Y axis before placing it. "
                     "When not given, it is on for i3 printers and off for the others, as in the GUI.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("avoid_extrusion_cali_region", coBool);
    def->label = L("Avoid extrusion calibrate region when arranging");
    def->tooltip = L("If enabled, Arrange will avoid extrusion calibrate region when placing objects.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("skip_modified_gcodes", coBool);
    def->label = L("Skip modified G-code in 3MF");
    def->tooltip = L("Skip the modified G-code in 3MF from printer or filament presets.");
    def->set_default_value(new ConfigOptionBool(false));

    def = this->add("makerlab_name", coString);
    def->label = L("MakerLab name");
    def->tooltip = L("MakerLab name to generate this 3MF.");
    def->cli_params = "name";
    def->set_default_value(new ConfigOptionString());

    def = this->add("makerlab_version", coString);
    def->label = L("MakerLab version");
    def->tooltip = L("MakerLab version to generate this 3MF.");
    def->cli_params = "version";
    def->set_default_value(new ConfigOptionString());

    def = this->add("metadata_name", coStrings);
    def->label = L("Metadata name list");
    def->tooltip = L("Metadata name list added into 3MF.");
    def->cli_params = "\"name1;name2;...\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("metadata_value", coStrings);
    def->label = L("Metadata value list");
    def->tooltip = L("Metadata value list added into 3MF.");
    def->cli_params = "\"value1;value2;...\"";
    def->set_default_value(new ConfigOptionStrings());

    def = this->add("allow_newer_file", coBool);
    def->label = L("Allow 3MF with newer version to be sliced");
    def->tooltip = L("Allow 3MF with newer version to be sliced.");
    def->set_default_value(new  ConfigOptionBool(false));

    def = this->add("allow_mix_temp", coBool);
    // internal use only, don't need translation
    def->label = "Allow filaments with high/low temperature to be printed together";
    def->tooltip = "Allow filaments with high/low temperature to be printed together.";
    def->set_default_value(new  ConfigOptionBool(false));
}

const CLIActionsConfigDef    cli_actions_config_def;
const CLITransformConfigDef  cli_transform_config_def;
const CLIMiscConfigDef       cli_misc_config_def;

DynamicPrintAndCLIConfig::PrintAndCLIConfigDef DynamicPrintAndCLIConfig::s_def;

void DynamicPrintAndCLIConfig::handle_legacy(t_config_option_key &opt_key, std::string &value) const
{
    if (cli_actions_config_def  .options.find(opt_key) == cli_actions_config_def  .options.end() &&
        cli_transform_config_def.options.find(opt_key) == cli_transform_config_def.options.end() &&
        cli_misc_config_def     .options.find(opt_key) == cli_misc_config_def     .options.end()) {
        PrintConfigDef::handle_legacy(opt_key, value);
    }
}

// SlicingStatesConfigDefs

// Create a new config definition with a label and tooltip
// Note: the L() macro is already used for LABEL and TOOLTIP
#define new_def(OPT_KEY, TYPE, LABEL, TOOLTIP)         def = this->add(OPT_KEY, TYPE);         def->label = L(LABEL);         def->tooltip = L(TOOLTIP);

ReadOnlySlicingStatesConfigDef::ReadOnlySlicingStatesConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("zhop", coFloat);
    def->label = L("Current Z-hop");
    def->tooltip = L("Contains Z-hop present at the beginning of the custom G-code block.");
}

ReadWriteSlicingStatesConfigDef::ReadWriteSlicingStatesConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("position", coFloats);
    def->label = L("Position");
    def->tooltip = L("Position of the extruder at the beginning of the custom G-code block. If the custom G-code travels somewhere else, "
                     "it should write to this variable so OrcaSlicer knows where it travels from when it gets control back.");

    def = this->add("e_retracted", coFloats);
    def->label = L("Retraction");
    def->tooltip = L("Retraction state at the beginning of the custom G-code block. If the custom G-code moves the extruder axis, "
                     "it should write to this variable so OrcaSlicer de-retracts correctly when it gets control back.");

    def = this->add("e_restart_extra", coFloats);
    def->label = L("Extra de-retraction");
    def->tooltip = L("Currently planned extra extruder priming after de-retraction.");

   def = this->add("e_position", coFloats);
   def->label = L("Absolute E position");
   def->tooltip = L("Current position of the extruder axis. Only used with absolute extruder addressing.");
}

OtherSlicingStatesConfigDef::OtherSlicingStatesConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("current_extruder", coInt);
    def->label = L("Current extruder");
    def->tooltip = L("Zero-based index of currently used extruder.");

    def = this->add("current_object_idx", coInt);
    def->label = L("Current object index");
    def->tooltip = L("Specific for sequential printing. Zero-based index of currently printed object.");

    def = this->add("has_wipe_tower", coBool);
    def->label = L("Has wipe tower");
    def->tooltip = L("Whether or not wipe tower is being generated in the print.");

    def = this->add("initial_extruder", coInt);
    def->label = L("Initial extruder");
    def->tooltip = L("Zero-based index of the first extruder used in the print. Same as initial_tool.");

    def = this->add("initial_tool", coInt);
    def->label = L("Initial tool");
    def->tooltip = L("Zero-based index of the first extruder used in the print. Same as initial_extruder.");

    def = this->add("is_extruder_used", coBools);
    def->label = L("Is extruder used?");
    def->tooltip = L("Vector of booleans stating whether a given extruder is used in the print.");

    def = this->add("num_extruders", coInt);
    def->label   = L("Number of extruders");
    def->tooltip = L("Total number of extruders, regardless of whether they are used in the current print.");

    // Options from PS not used in Orca
    //    def = this->add("initial_filament_type", coString);
    //    def->label = L("Initial filament type");
    //    def->tooltip = L("String containing filament type of the first used extruder.");

    def          = this->add("has_single_extruder_multi_material_priming", coBool);
    def->label   = L("Has single extruder MM priming");
    def->tooltip = L("Are the extra multi-material priming regions used in this print?");

    new_def("initial_no_support_extruder", coInt, L("Initial no support extruder"), L("Zero-based index of the first extruder used for printing without support. Same as initial_no_support_tool."));
    new_def("initial_no_support_nozzle_id", coInt, L("Initial non-support nozzle"), L("Zero-based logical nozzle index used first for printing the object without support."));
    new_def("in_head_wrap_detect_zone", coBool, L("In head wrap detect zone"), L("Indicates if the first layer overlaps with the head wrap zone."));
    new_def("curr_bed_type", coString, L("Current bed type"), L("Name of the currently selected bed plate type (e.g. 'Textured PEI Plate', 'Smooth High Temp Plate')."));
    new_def("imex_mode", coString, L("IDEX/IQEX active mode"), L("Name of the active IDEX/IQEX parallel print mode for this plate (e.g. 'primary', 'mirror', 'copy'). Empty string if IDEX/IQEX is not enabled."));
    new_def("imex_mode_index", coInt, L("IDEX/IQEX active mode index"), L("Zero-based index of the active IDEX/IQEX parallel print mode within imex_mode_names."));
    new_def("imex_mode_gcode", coString, L("IDEX/IQEX active mode G-code"), L("The raw mode G-code template for the active IDEX/IQEX parallel print mode, after placeholder evaluation. Globals defined here flow into machine_start_gcode."));
}

PrintStatisticsConfigDef::PrintStatisticsConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("extruded_volume", coFloats);
    def->label = L("Volume per extruder");
    def->tooltip = L("Total filament volume extruded per extruder during the entire print.");

    def = this->add("total_toolchanges", coInt);
    def->label = L("Total tool changes");
    def->tooltip = L("Number of tool changes during the print.");

    def = this->add("extruded_volume_total", coFloat);
    def->label = L("Total volume");
    def->tooltip = L("Total volume of filament used during the entire print.");

    def = this->add("extruded_weight", coFloats);
    def->label = L("Weight per extruder");
    def->tooltip = L("Weight per extruder extruded during the entire print. Calculated from filament_density value in Filament Settings.");

    def = this->add("extruded_weight_total", coFloat);
    def->label = L("Total weight");
    def->tooltip = L("Total weight of the print. Calculated from filament_density value in Filament Settings.");

    def = this->add("total_layer_count", coInt);
    def->label = L("Total layer count");
    def->tooltip = L("Number of layers in the entire print.");

    def = this->add("normal_print_time", coString);
    def->label = L("Print time (normal mode)");
    def->tooltip = L("Estimated print time when printed in normal mode (i.e. not in silent mode). Same as print_time.");

    //def = this->add("num_printing_extruders", coInt);
    //def->label = L("Number of printing extruders");
    //def->tooltip = L("Number of extruders used during the print.");

    def = this->add("print_time", coString);
    def->label = L("Print time (normal mode)");
    def->tooltip = L("Estimated print time when printed in normal mode (i.e. not in silent mode). Same as normal_print_time.");

    def = this->add("printing_filament_types", coString);
    def->label = L("Used filament types");
    def->tooltip = L("Underscore-separated list of all filament types used during the print.");

    def = this->add("silent_print_time", coString);
    def->label = L("Print time (silent mode)");
    def->tooltip = L("Estimated print time when printed in silent mode.");

    def = this->add("total_cost", coFloat);
    def->label = L("Total cost");
    def->tooltip = L("Total cost of all material used in the print. Calculated from filament_cost value in Filament Settings.");

    def = this->add("total_weight", coFloat);
    def->label = L("Total weight");
    def->tooltip = L("Total weight of the print. Calculated from filament_density value in Filament Settings.");

    def = this->add("total_wipe_tower_cost", coFloat);
    def->label = L("Total wipe tower cost");
    def->tooltip = L("Total cost of the material wasted on the wipe tower. Calculated from filament_cost value in Filament Settings.");

    def = this->add("total_wipe_tower_filament", coFloat);
    def->label = L("Total wipe tower filament");
    def->tooltip = L("Total length of filament used on the wipe tower, in mm.");

    def = this->add("used_filament", coFloat);
    def->label = L("Used filament");
    def->tooltip = L("Total length of filament used in the print.");

    def = this->add("print_time_total_sec", coString);
    def->label = L("Print time (total seconds)");
    def->tooltip = L("Total estimated print time in seconds. Replaced with actual value during post-processing.");

    def = this->add("print_time_day", coString);
    def->label = L("Print time (days component)");
    def->tooltip = L("Estimated print time day component (normal mode). Replaced with actual value during post-processing.");

    def = this->add("print_time_hour", coString);
    def->label = L("Print time (hours component)");
    def->tooltip = L("Estimated print time hour component (normal mode). Replaced with actual value during post-processing.");

    def = this->add("print_time_minute", coString);
    def->label = L("Print time (minutes component)");
    def->tooltip = L("Estimated print time minute component (normal mode). Replaced with actual value during post-processing.");

    def = this->add("print_time_sec", coString);
    def->label = L("Print time (seconds component)");
    def->tooltip = L("Estimated print time second component (normal mode). Replaced with actual value during post-processing.");

    def = this->add("used_filament_length", coString);
    def->label = L("Filament length (meters)");
    def->tooltip = L("Total filament length used in meters. Replaced with actual value during post-processing.");
}

ObjectsInfoConfigDef::ObjectsInfoConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("num_objects", coInt);
    def->label = L("Number of objects");
    def->tooltip = L("Total number of objects in the print.");

    def = this->add("num_instances", coInt);
    def->label = L("Number of instances");
    def->tooltip = L("Total number of object instances in the print, summed over all objects.");

    def = this->add("scale", coStrings);
    def->label = L("Scale per object");
    def->tooltip = L("Contains a string with the information about what scaling was applied to the individual objects. "
                     "Indexing of the objects is zero-based (first object has index 0).\n"
                     "Example: 'x:100% y:50% z:100%'.");

    def = this->add("input_filename_base", coString);
    def->label = L("Input filename without extension");
    def->tooltip = L("Source filename of the first object, without extension.");

    new_def("input_filename", coString, L("Full input filename"), L("Source filename of the first object."));
    new_def("plate_name", coString, L("Plate name"), L("Name of the plate sliced."));
}

DimensionsConfigDef::DimensionsConfigDef()
{
    ConfigOptionDef* def;

    const std::string point_tooltip   = L("The vector has two elements: X and Y coordinate of the point. Values in mm.");
    const std::string bb_size_tooltip = L("The vector has two elements: X and Y dimension of the bounding box. Values in mm.");

    def = this->add("first_layer_print_convex_hull", coPoints);
    def->label = L("First layer convex hull");
    def->tooltip = L("Vector of points of the first layer convex hull. Each element has the following format:"
                     "'[x, y]' (x and y are floating-point numbers in mm).");

    def = this->add("first_layer_print_min", coFloats);
    def->label = L("Bottom-left corner of the first layer bounding box");
    def->tooltip = point_tooltip;

    def = this->add("first_layer_print_max", coFloats);
    def->label = L("Top-right corner of the first layer bounding box");
    def->tooltip = point_tooltip;

    def = this->add("first_layer_print_size", coFloats);
    def->label = L("Size of the first layer bounding box");
    def->tooltip = bb_size_tooltip;

    def = this->add("print_bed_min", coFloats);
    def->label = L("Bottom-left corner of print bed bounding box");
    def->tooltip = point_tooltip;

    def = this->add("print_bed_max", coFloats);
    def->label = L("Top-right corner of print bed bounding box");
    def->tooltip = point_tooltip;

    def = this->add("print_bed_size", coFloats);
    def->label = L("Size of the print bed bounding box");
    def->tooltip = bb_size_tooltip;

    new_def("first_layer_center_no_wipe_tower", coFloats, L("First layer center without wipe tower"), point_tooltip);
    new_def("first_layer_height", coFloat, L("First layer height"), L("Height of the first layer."));
}

TemperaturesConfigDef::TemperaturesConfigDef()
{
    ConfigOptionDef* def;

    new_def("bed_temperature", coInts, L("Bed temperature"), L("Vector of bed temperatures for each extruder/filament."))
    new_def("bed_temperature_initial_layer", coInts, L("First layer bed temperature"), L("Vector of first layer bed temperatures for each extruder/filament. Provides the same value as first_layer_bed_temperature."))
    new_def("bed_temperature_initial_layer_single", coInt, L("First layer bed temperature (initial extruder)"), L("First layer bed temperature for the initial extruder. Same as bed_temperature_initial_layer[initial_extruder]"))
    new_def("chamber_temperature", coInts, L("Chamber temperature"), L("Vector of chamber temperatures for each extruder/filament."))
    new_def("chamber_minimal_temperature", coInts, L("Chamber minimal temperature"), L("Vector of minimal chamber temperatures for each extruder/filament."))
    new_def("overall_chamber_temperature", coInt, L("Overall chamber temperature"), L("Overall chamber temperature. This value is the maximum chamber temperature of any extruder/filament used."))
    new_def("first_layer_bed_temperature", coInts, L("First layer bed temperature"), L("Vector of first layer bed temperatures for each extruder/filament. Provides the same value as bed_temperature_initial_layer."))
    new_def("first_layer_temperature", coInts, L("First layer temperature"), L("Vector of first layer temperatures for each extruder/filament."))
}


TimestampsConfigDef::TimestampsConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("timestamp", coString);
    def->label = L("Timestamp");
    def->tooltip = L("String containing current time in yyyyMMdd-hhmmss format.");

    def = this->add("year", coInt);
    def->label = L("Year");

    def = this->add("month", coInt);
    def->label = L("Month");

    def = this->add("day", coInt);
    def->label = L("Day");

    def = this->add("hour", coInt);
    def->label = L("Hour");

    def = this->add("minute", coInt);
    def->label = L("Minute");

    def = this->add("second", coInt);
    def->label = L("Second");
}

OtherPresetsConfigDef::OtherPresetsConfigDef()
{
    ConfigOptionDef* def;

    def = this->add("print_preset", coString);
    def->label = L("Print preset name");
    def->tooltip = L("Name of the print preset used for slicing.");

    def = this->add("filament_preset", coString);
    def->label = L("Filament preset name");
    def->tooltip = L("Names of the filament presets used for slicing. The variable is a vector "
                     "containing one name for each extruder.");

    def = this->add("printer_preset", coString);
    def->label = L("Printer preset name");
    def->tooltip = L("Name of the printer preset used for slicing.");

    def = this->add("physical_printer_preset", coString);
    def->label = L("Physical printer name");
    def->tooltip = L("Name of the physical printer used for slicing.");
}


static std::map<t_custom_gcode_key, t_config_option_keys> s_CustomGcodeSpecificPlaceholders{
    // Machine G-code
    {"file_start_gcode",           {}},
    {"machine_start_gcode",         {}},
    {"machine_end_gcode",           {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id",
                                      "current_filament_id", "current_extruder_id", "current_nozzle_id",
                                      "nozzle_diameter_at_nozzle_id", "nozzle_volume_types"}},
    {"before_layer_change_gcode",   {"layer_num", "layer_z", "max_layer_z"}},
    {"layer_change_gcode",          {"layer_num", "layer_z", "max_layer_z", "most_used_physical_extruder_id",
                                      "current_filament_id", "current_nozzle_id", "curr_y_acceleration_limit",
                                      "curr_accumulated_mass", "previous_layer_mass", "curr_layer_mass"}},
    {"time_lapse_gcode",            {"layer_num", "layer_z", "max_layer_z", "most_used_physical_extruder_id",
                                      "curr_physical_extruder_id", "timelapse_pos_x", "timelapse_pos_y",
                                      "has_timelapse_safe_pos", "timelapse_inline_photo",
                                      "farthest_point_timelapse_enabled", "clear_to_x0"}},
    {"wrapping_detection_gcode",    {"layer_num", "layer_z", "max_layer_z", "most_used_physical_extruder_id",
                                      "curr_physical_extruder_id"}},
    {"change_filament_gcode",       {"layer_num", "layer_z", "max_layer_z", "next_extruder", "previous_extruder",
                               "current_hotend", "next_hotend", "current_nozzle_id", "next_nozzle_id",
                               "current_filament_id", "next_filament_id", "old_extruder_variant", "new_extruder_variant",
                               "nozzle_diameter_at_nozzle_id", "nozzle_volume_types", "filament_retract_length_nc",
                               "new_extruder_retracted_length", "outer_wall_volumetric_speed", "fan_speed",
                               "first_flush_volume", "flush_length_1", "flush_length_2", "flush_length_3", "flush_length_4",
                               "flush_length", "flush_volumetric_speeds", "flush_temperatures", "filament_cooling_before_tower",
                               "wipe_avoid_perimeter", "wipe_avoid_pos_x", "is_prime_tower_interface",
                               "filament_tower_interface_purge_volume", "filament_tower_interface_print_temp",
                               "wipe_tower_wait_pos_x", "wipe_tower_wait_pos_y", "wipe_tower_wait_pos_valid",
                               "wipe_tower_center_pos_x", "wipe_tower_center_pos_y", "wipe_tower_center_pos_valid",
                               "temperature", "nozzle_temperature", "first_layer_temperature", "nozzle_temperature_initial_layer",
                               "new_filament_e_feedrate", "new_filament_temp", "new_retract_length",
                               "new_retract_length_toolchange", "old_filament_e_feedrate", "old_filament_temp", "old_retract_length",
                               "old_retract_length_toolchange", "relative_e_axis", "second_flush_volume", "toolchange_count", "toolchange_z",
                               "travel_point_1_x", "travel_point_1_y", "travel_point_2_x", "travel_point_2_y", "travel_point_3_x",
                               "travel_point_3_y", "x_after_toolchange", "y_after_toolchange", "z_after_toolchange"}},
    {"change_extrusion_role_gcode", {"layer_num", "layer_z", "extrusion_role", "last_extrusion_role"}},
    {"filament_change_extrusion_role_gcode", {"layer_num", "layer_z", "extrusion_role", "last_extrusion_role"}},
    {"process_change_extrusion_role_gcode", {"layer_num", "layer_z", "extrusion_role", "last_extrusion_role"}},
    {"printing_by_object_gcode",    {}},
    {"machine_pause_gcode",         {}},
    {"template_custom_gcode",       {}},
    // Filament G-code
    {"filament_start_gcode",        {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id",
                                      "current_filament_id", "current_extruder_id", "current_nozzle_id",
                                      "nozzle_diameter_at_nozzle_id", "nozzle_volume_types",
                                      "retraction_distance_when_cut", "long_retraction_when_cut",
                                      "temperature", "nozzle_temperature", "first_layer_temperature",
                                      "nozzle_temperature_initial_layer"}},
    {"filament_end_gcode",          {"layer_num", "layer_z", "max_layer_z", "filament_extruder_id",
                                      "current_filament_id", "current_extruder_id", "current_nozzle_id",
                                      "nozzle_diameter_at_nozzle_id", "nozzle_volume_types",
                                      "retraction_distance_when_cut", "long_retraction_when_cut",
                                      "temperature", "nozzle_temperature", "first_layer_temperature",
                                      "nozzle_temperature_initial_layer"}},
};

const std::map<t_custom_gcode_key, t_config_option_keys>& custom_gcode_specific_placeholders()
{
    return s_CustomGcodeSpecificPlaceholders;
}

CustomGcodeSpecificConfigDef::CustomGcodeSpecificConfigDef()
{
    ConfigOptionDef* def;

// Common Defs
    def = this->add("layer_num", coInt);
    def->label = L("Layer number");
    def->tooltip = L("Index of the current layer. The index is zero-based (first layer has index 0). Before the first "
                     "layer starts, it is -1. In extrusion role change G-code, the index is one-based (first layer has index 1).");

    def = this->add("layer_z", coFloat);
    def->label = L("Layer Z");
    def->tooltip = L("Height of the current layer above the print bed, measured to the top of the layer.");

    def = this->add("max_layer_z", coFloat);
    def->label = L("Maximal layer Z");
    def->tooltip = L("Height of the last layer above the print bed.");

    def = this->add("filament_extruder_id", coInt);
    def->label = L("Filament extruder ID");
    def->tooltip = L("In filament start G-code, the index of the filament that is being loaded. In filament end G-code, "
                     "the index of the filament that is being unloaded. The index is zero-based (first filament has "
                     "index 0). At a tool change, filament end G-code gets the extruder index instead, unless the Type 1 "
                     "wipe tower does the tool change. Machine end G-code gets the value from the last filament end "
                     "G-code at the end of the print.");

    new_def("current_filament_id", coInt, L("Current filament ID"), L("Index of the currently active filament. The index is zero-based (first filament has index 0)."));
    new_def("current_extruder_id", coInt, L("Current extruder ID"), L("Index of the currently active physical extruder. The index is zero-based (first extruder has index 0)."));
    new_def("current_nozzle_id", coInt, L("Current nozzle ID"), L("Index of the currently active nozzle. The index is zero-based (first nozzle has index 0)."));
    new_def("nozzle_diameter_at_nozzle_id", coFloats, L("Nozzle diameters"), L("Nozzle diameters indexed by nozzle ID."));
    new_def("nozzle_volume_types", coStrings, L("Nozzle volume types"),
            // TRN The quoted values are G-code identifiers; keep them in English.
            L("Nozzle volume types indexed by nozzle ID, such as \"Standard\" or \"High Flow\"."));
    new_def("retraction_distance_when_cut", coFloat, L("Retraction distance when cut"), L("Retraction distance used when cutting filament."));
    new_def("long_retraction_when_cut", coBool, L("Long retraction when cut"), L("Whether long retraction is used when cutting filament."));

// layer_change_gcode
    new_def("most_used_physical_extruder_id", coInt, L("Most-used physical extruder ID"), L("Index of the physical extruder used most often on the current layer. The index is zero-based (first extruder has index 0)."));
    new_def("curr_y_acceleration_limit", coFloat, L("Current Y acceleration limit"), L("Current Y-axis acceleration limit after the bed-mass adjustment."));
    new_def("curr_accumulated_mass", coFloat, L("Current accumulated mass"), L("Accumulated printed mass at the current layer."));
    new_def("previous_layer_mass", coFloat, L("Previous layer mass"), L("Printed mass of the previous layer."));
    new_def("curr_layer_mass", coFloat, L("Previous layer mass"), L("Same as previous_layer_mass. Bambu Studio uses this name."));

// time_lapse_gcode
    new_def("curr_physical_extruder_id", coInt, L("Current physical extruder ID"), L("Index of the physical extruder active for the current layer. The index is zero-based (first extruder has index 0)."));
    new_def("timelapse_pos_x", coInt, L("Timelapse position X"), L("Selected X position for timelapse capture."));
    new_def("timelapse_pos_y", coInt, L("Timelapse position Y"), L("Selected Y position for timelapse capture."));
    new_def("has_timelapse_safe_pos", coBool, L("Has timelapse safe position"), L("Whether a safe timelapse position was found."));
    new_def("timelapse_inline_photo", coBool, L("Timelapse inline photo"), L("Whether the photo is taken where the nozzle already is, without moving to a safe timelapse position first."));
    new_def("farthest_point_timelapse_enabled", coBool, L("Farthest-point timelapse enabled"), L("Whether farthest-point timelapse positioning is active."));
    new_def("clear_to_x0", coBool, L("Clear path to X0"), L("Whether the nozzle can move to X0 at the current height without hitting another printed object."));

// change_filament_gcode
    new_def("previous_extruder", coInt, L("Previous extruder"), L("Index of the filament that is being unloaded. The index is zero-based (first filament has index 0). At the start of the print, when no filament is loaded yet, it is -1."));
    new_def("next_extruder", coInt, L("Next extruder"), L("Index of the filament that is being loaded. The index is zero-based (first filament has index 0)."));
    new_def("current_hotend", coInt, L("Current hotend"), L("Hotend of the outgoing filament, given as its zero-based extruder index. On Bambu printers it is -1, or the nozzle ID when a filament moves between nozzles across layers."));
    new_def("next_hotend", coInt, L("Next hotend"), L("Hotend of the incoming filament, given as its zero-based extruder index. On Bambu printers it is -1, or the nozzle ID when a filament moves between nozzles across layers."));
    new_def("next_nozzle_id", coInt, L("Next nozzle ID"), L("Index of the nozzle associated with the incoming filament. The index is zero-based (first nozzle has index 0)."));
    new_def("next_filament_id", coInt, L("Next filament ID"), L("Index of the incoming filament. The index is zero-based (first filament has index 0)."));
    new_def("old_extruder_variant", coString, L("Old extruder variant"),
            // TRN The quoted value is a G-code identifier; keep it in English.
            L("Extruder type and nozzle volume type of the outgoing extruder, such as \"Direct Drive High Flow\"."));
    new_def("new_extruder_variant", coString, L("New extruder variant"),
            // TRN The quoted value is a G-code identifier; keep it in English.
            L("Extruder type and nozzle volume type of the incoming extruder, such as \"Direct Drive High Flow\"."));
    new_def("filament_retract_length_nc", coFloat, L("Filament nozzle-change retract length"), L("Nozzle-change retraction length of the outgoing filament."));
    new_def("new_extruder_retracted_length", coFloat, L("New extruder retracted length"), L("Retraction length still applied to the incoming extruder from when it was parked."));
    new_def("outer_wall_volumetric_speed", coFloat, L("Outer wall volumetric speed"), L("Volumetric speed used for the outer wall."));
    new_def("relative_e_axis", coBool, L("Relative e-axis"), L("Indicates if relative positioning is being used."));
    new_def("toolchange_count", coInt, L("Toolchange count"), L("The number of toolchanges throughout the print."));
    new_def("toolchange_z", coFloat, L("Toolchange Z"), L("The Z position during the toolchange."));
    new_def("fan_speed", coNone, "", ""); //Option is no longer used and is zeroed by placeholder parser for compatability
    new_def("old_retract_length", coFloat, L("Old retract length"), L("The retraction length of the previous filament."));
    new_def("new_retract_length", coFloat, L("New retract length"), L("The retraction length of the new filament."));
    new_def("old_retract_length_toolchange", coFloat, L("Old retract length toolchange"), L("The toolchange retraction length of the previous filament."));
    new_def("new_retract_length_toolchange", coFloat, L("New retract length toolchange"), L("The toolchange retraction length of the new filament."));
    new_def("old_filament_temp", coInt, L("Old filament temp"), L("The old filament temp."));
    new_def("new_filament_temp", coInt, L("New filament temp"), L("The new filament temp."));
    new_def("x_after_toolchange", coFloat, L("X after toolchange"), L("The X pos after toolchange."));
    new_def("y_after_toolchange", coFloat, L("Y after toolchange"), L("The Y pos after toolchange."));
    new_def("z_after_toolchange", coFloat, L("Z after toolchange"), L("The Z pos after toolchange."));
    new_def("first_flush_volume", coFloat, L("First flush volume"), L("First half of the planned purge length, in mm of filament."));
    new_def("second_flush_volume", coFloat, L("Second flush volume"), L("Second half of the planned purge length, in mm of filament."));
    new_def("old_filament_e_feedrate", coInt, L("Old filament e feedrate"), L("The old filament extruder feedrate."));
    new_def("new_filament_e_feedrate", coInt, L("New filament e feedrate"), L("The new filament extruder feedrate."));
    new_def("travel_point_1_x", coFloat, L("Travel point 1 X"), L("The travel point 1 X."));
    new_def("travel_point_1_y", coFloat, L("Travel point 1 Y"), L("The travel point 1 Y."));
    new_def("travel_point_2_x", coFloat, L("Travel point 2 X"), L("The travel point 2 X."));
    new_def("travel_point_2_y", coFloat, L("Travel point 2 Y"), L("The travel point 2 Y."));
    new_def("travel_point_3_x", coFloat, L("Travel point 3 X"), L("The travel point 3 X."));
    new_def("travel_point_3_y", coFloat, L("Travel point 3 Y"), L("The travel point 3 Y."));
    new_def("flush_length_1", coFloat, L("Flush Length 1"), L("The first flush length."));
    new_def("flush_length_2", coFloat, L("Flush Length 2"), L("The second flush length."));
    new_def("flush_length_3", coFloat, L("Flush Length 3"), L("The third flush length."));
    new_def("flush_length_4", coFloat, L("Flush Length 4"), L("The fourth flush length."));
    new_def("flush_length", coFloat, L("Flush length"), L("Total flush length."));
    new_def("flush_volumetric_speeds", coFloats, L("Flush volumetric speeds"), L("Flush volumetric speeds for each filament."));
    new_def("flush_temperatures", coInts, L("Flush temperatures"), L("Flush temperatures for each filament."));
    new_def("filament_cooling_before_tower", coFloats, L("Filament cooling before tower"), L("Temperature drop before entering the wipe tower."));
    new_def("wipe_avoid_perimeter", coBool, L("Avoid wipe perimeter"), L("Whether travel should avoid the wipe perimeter."));
    new_def("wipe_avoid_pos_x", coFloat, L("Wipe tower avoidance X"), L("X position just beside the wipe tower that the nozzle moves to so it stays clear of the tower."));
    new_def("is_prime_tower_interface", coBool, L("Prime tower interface"), L("Whether the current purge is for the prime tower interface layer (where different materials meet)."));
    new_def("filament_tower_interface_purge_volume", coFloat, L("Interface layer purge length"), L("Purge length for prime tower interface layer (where different materials meet)."));
    new_def("filament_tower_interface_print_temp", coInt, L("Interface layer print temperature"), L("Print temperature for prime tower interface layer (where different materials meet)."));
    new_def("wipe_tower_wait_pos_x", coFloat, L("Wipe tower wait position X"), L("X coordinate of the nozzle's wipe-tower wait position, 2 mm outside the tower edge."));
    new_def("wipe_tower_wait_pos_y", coFloat, L("Wipe tower wait position Y"), L("Y coordinate of the nozzle's wipe-tower wait position."));
    new_def("wipe_tower_wait_pos_valid", coBool, L("Wipe tower wait position valid"), L("Whether the wait position is set, which is the case when the print has a wipe tower."));
    new_def("wipe_tower_center_pos_x", coFloat, L("Wipe tower wait position X"), L("Same as wipe_tower_wait_pos_x. Bambu Studio uses this name."));
    new_def("wipe_tower_center_pos_y", coFloat, L("Wipe tower wait position Y"), L("Same as wipe_tower_wait_pos_y. Bambu Studio uses this name."));
    new_def("wipe_tower_center_pos_valid", coBool, L("Wipe tower wait position valid"), L("Same as wipe_tower_wait_pos_valid. Bambu Studio uses this name."));
    new_def("temperature", coInts, L("Temperature"), L("Nozzle temperatures indexed by filament."));
    new_def("nozzle_temperature", coInts, L("Nozzle temperature"), L("Nozzle temperatures indexed by filament."));
    new_def("first_layer_temperature", coInts, L("First layer temperature"), L("First-layer nozzle temperatures indexed by filament."));
    new_def("nozzle_temperature_initial_layer", coInts, L("First layer nozzle temperature"), L("First-layer nozzle temperatures indexed by filament."));

// change_extrusion_role_gcode
    // The whole tooltip is one literal so that the GUI can look it up in the catalog.
    def = this->add("extrusion_role", coString);
    def->label = L("Extrusion role");
    // TRN The quoted values are G-code identifiers; keep them in English.
    def->tooltip = L("The new extrusion role/type that is going to be used\nPossible values:\n[\"Perimeter\", \"ExternalPerimeter\", "
                     "\"OverhangPerimeter\", \"InternalInfill\", \"SolidInfill\", \"TopSolidInfill\", \"BottomSurface\", \"BridgeInfill\", \"GapFill\", \"Ironing\", "
                     "\"Skirt\", \"Brim\", \"SupportMaterial\", \"SupportMaterialInterface\", \"SupportTransition\", \"WipeTower\", \"Mixed\"]");

    def = this->add("last_extrusion_role", coString);
    def->label = L("Last extrusion role");
    // TRN The quoted values are G-code identifiers; keep them in English.
    def->tooltip = L("The previously used extrusion role/type\nPossible values:\n[\"Perimeter\", \"ExternalPerimeter\", "
                     "\"OverhangPerimeter\", \"InternalInfill\", \"SolidInfill\", \"TopSolidInfill\", \"BottomSurface\", \"BridgeInfill\", \"GapFill\", \"Ironing\", "
                     "\"Skirt\", \"Brim\", \"SupportMaterial\", \"SupportMaterialInterface\", \"SupportTransition\", \"WipeTower\", \"Mixed\"]");
}

const CustomGcodeSpecificConfigDef custom_gcode_specific_config_def;

#undef new_def

uint64_t ModelConfig::s_last_timestamp = 1;

static Points to_points(const std::vector<Vec2d> &dpts)
{
    Points pts; pts.reserve(dpts.size());
    for (auto &v : dpts)
        pts.emplace_back( coord_t(scale_(v.x())), coord_t(scale_(v.y())) );
    return pts;
}

Polygon get_shared_poly(const std::vector<Pointfs>& extruder_polys, const Pointfs& bed)
{
    Polygon result;
    bool    limited = false;
    for (const Pointfs& extruder_area : extruder_polys) {
        // Not a shape: this extruder reaches the whole bed.
        if (extruder_area.size() < 3)
            continue;
        Polygon extruder_poly;
        extruder_poly.points = to_points(extruder_area);
        if (!limited) {
            result  = std::move(extruder_poly);
            limited = true;
            continue;
        }
        Polygons shared = intersection(extruder_poly, result);
        if (shared.empty())
            return {};
        result = shared.front();
    }
    if (!limited)
        result.points = to_points(make_counter_clockwise(bed));
    return result;
}

// Objects are placed on the area every extruder reaches. Without one, an object can still be printed
// by the extruders that reach it, so place on the whole bed: slicing rejects what cannot be reached.
static Points placement_bed_shape(const std::vector<Pointfs>& extruder_polys, const Pointfs& bed)
{
    Points shared = get_shared_poly(extruder_polys, bed).points;
    return shared.empty() ? to_points(make_counter_clockwise(bed)) : shared;
}

Points get_bed_shape(const DynamicPrintConfig &config, bool use_share)
{
    const ConfigOptionPoints *bed_shape_opt = config.opt<ConfigOptionPoints>("printable_area");
    if (!bed_shape_opt) {

        // Here, it is certain that the bed shape is missing, so an infinite one
        // has to be used, but still, the center of bed can be queried
        if (auto center_opt = config.opt<ConfigOptionPoint>("center"))
            return { scaled(center_opt->value) };

        return {};
    }

    if (use_share) {
        const ConfigOptionPointsGroups *extruder_area_opt = config.opt<ConfigOptionPointsGroups>("extruder_printable_area");
        if (extruder_area_opt)
            return placement_bed_shape(extruder_area_opt->values, bed_shape_opt->values);
    }
    return to_points(make_counter_clockwise(bed_shape_opt->values));
}

Points get_bed_shape(const PrintConfig &cfg, bool use_share)
{
    if (use_share)
        return placement_bed_shape(cfg.extruder_printable_area.values, cfg.printable_area.values);
    return to_points(make_counter_clockwise(cfg.printable_area.values));
}

Points get_bed_shape(const SLAPrinterConfig &cfg) { return to_points(make_counter_clockwise(cfg.printable_area.values)); }

bool is_valid_bed_exclude_area(const Pointfs &points)
{
    if (points.size() < 3)
        return false;

    for (const Vec2d &point : points) {
        if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
            return false;
    }

    const Polygon polygon = Polygon::new_scale(points);
    const Points &vertices = polygon.points;
    if (polygon.area() == 0.0)
        return false;

    const auto edges_cross = [](const Point &first_start, const Point &first_end,
                                const Point &second_start, const Point &second_end) {
        const int first_start_side = int128::orient(first_start, first_end, second_start);
        const int first_end_side = int128::orient(first_start, first_end, second_end);
        const int second_start_side = int128::orient(second_start, second_end, first_start);
        const int second_end_side = int128::orient(second_start, second_end, first_end);
        return first_start_side != 0 && first_end_side != 0 &&
               second_start_side != 0 && second_end_side != 0 &&
               first_start_side != first_end_side && second_start_side != second_end_side;
    };

    const size_t count = vertices.size();
    for (size_t idx = 0; idx + 2 < count; ++idx) {
        const size_t end = idx == 0 ? count - 1 : count;
        for (size_t other = idx + 2; other < end; ++other) {
            if (edges_cross(
                    vertices[idx], vertices[idx + 1], vertices[other], vertices[(other + 1) % count]))
                return false;
        }
    }

    return true;
}

namespace {

static bool looks_like_bed_exclusion_volume_syntax(const std::string &value)
{
    return value.find('|') != std::string::npos || (value.find("..") != std::string::npos && value.find(';') != std::string::npos);
}

static bool parse_double_token(const std::string &text, double &out)
{
    std::string token = text;
    boost::trim(token);
    if (token.empty())
        return false;

    size_t parsed = 0;
    out = string_to_double_decimal_point(token, &parsed);
    return parsed == token.size() && std::isfinite(out);
}

static bool parse_z_range_token(
    const std::string &token_in,
    const double printable_height,
    double &z_min,
    double &z_max,
    bool &has_z)
{
    std::string token = token_in;
    boost::trim(token);
    if (token.empty())
        return false;

    size_t range_pos = token.find("..");
    if (range_pos == std::string::npos)
        return false;

    std::string min_token = token.substr(0, range_pos);
    std::string max_token = token.substr(range_pos + 2);
    boost::trim(min_token);
    boost::trim(max_token);

    double parsed_min = 0.0;
    double parsed_max = printable_height;
    if (! min_token.empty() && ! parse_double_token(min_token, parsed_min))
        return false;
    if (! max_token.empty() && ! parse_double_token(max_token, parsed_max))
        return false;

    z_min = std::clamp(parsed_min, 0.0, printable_height);
    z_max = std::clamp(parsed_max, 0.0, printable_height);
    has_z = true;
    // A range wholly outside the printable height clamps to a plane, which is
    // not a volume and must not participate in conservative unknown-Z checks.
    return z_min < z_max;
}

static std::optional<Polygon> parse_exclude_polygon_points(const std::string &points_str)
{
    Pointfs points;
    std::vector<std::string> point_tokens;
    boost::split(point_tokens, points_str, boost::is_any_of(","));
    points.reserve(point_tokens.size());
    for (std::string point_token : point_tokens) {
        boost::trim(point_token);
        const size_t separator = point_token.find('x');
        if (separator == std::string::npos || point_token.find('x', separator + 1) != std::string::npos)
            return std::nullopt;

        double x = 0.0;
        double y = 0.0;
        if (!parse_double_token(point_token.substr(0, separator), x) ||
            !parse_double_token(point_token.substr(separator + 1), y) ||
            !std::isfinite(x) || !std::isfinite(y))
            return std::nullopt;
        points.emplace_back(x, y);
    }
    if (!is_valid_bed_exclude_area(points))
        return std::nullopt;

    Polygon polygon;
    polygon.points.reserve(points.size());
    for (const Vec2d &pt : points)
        polygon.points.emplace_back(scale_(pt.x()), scale_(pt.y()));
    polygon.make_counter_clockwise();
    return polygon;
}

static void append_legacy_bed_exclude_regions(
    std::vector<BedExcludeRegion> &out,
    const Pointfs &legacy_points,
    const double printable_height)
{
    if (!is_valid_bed_exclude_area(legacy_points))
        return;

    Polygon polygon;
    polygon.points.reserve(legacy_points.size());
    for (const Vec2d &pt : legacy_points)
        polygon.points.emplace_back(scale_(pt.x()), scale_(pt.y()));
    polygon.make_counter_clockwise();

    out.push_back({ std::move(polygon), 0.0, printable_height,
                    BedExcludeRegion::Purpose::MaterialKeepout, false });
}

static void append_bed_exclusion_volume_regions(
    std::vector<BedExcludeRegion> &out,
    const std::string &region_specs_raw,
    const double printable_height)
{
    std::vector<std::string> region_specs;
    boost::split(region_specs, region_specs_raw, boost::is_any_of("|\n"));

    for (const std::string &spec_raw : region_specs) {
        std::string spec = spec_raw;
        boost::trim(spec);
        if (spec.empty())
            continue;

        std::vector<std::string> fields;
        boost::split(fields, spec, boost::is_any_of(";"));

        double z_min = 0.0;
        double z_max = printable_height;
        bool has_z_range = false;
        std::string points_field;
        bool invalid_z = false;

        for (std::string field : fields) {
            boost::trim(field);
            if (field.empty())
                continue;

            bool parsed_z_range = parse_z_range_token(field, printable_height, z_min, z_max, has_z_range);
            if (parsed_z_range)
                continue;

            if (field.find("..") != std::string::npos && field.find('x') == std::string::npos) {
                invalid_z = true;
                break;
            }

            if (boost::algorithm::istarts_with(field, "points="))
                field = field.substr(std::string("points=").size());
            else if (boost::algorithm::istarts_with(field, "polygon="))
                field = field.substr(std::string("polygon=").size());

            points_field = field;
        }

        if (invalid_z)
            continue;

        if (! has_z_range) {
            z_min = 0.0;
            z_max = printable_height;
        }

        if (z_min >= z_max)
            continue;

        std::optional<Polygon> polygon = parse_exclude_polygon_points(points_field);
        if (! polygon)
            continue;

        out.push_back({ std::move(*polygon), z_min, z_max,
                        BedExcludeRegion::Purpose::CollisionVolume, has_z_range });
    }
}

static bool has_nonempty_string(const std::string &value)
{
    return std::any_of(value.begin(), value.end(), [](const char c) { return !std::isspace(static_cast<unsigned char>(c)); });
}

static bool collision_volumes_configured(
    const std::string &shared_specs,
    const BedExcludeVolumeMode mode,
    const std::vector<std::string> &per_extruder_specs)
{
    if (mode == BedExcludeVolumeMode::PerExtruder)
        return std::any_of(per_extruder_specs.begin(), per_extruder_specs.end(), has_nonempty_string);
    return has_nonempty_string(shared_specs);
}

static std::vector<BedExcludeRegion> parse_master_bed_excluded_regions(
    const Pointfs &legacy_points,
    const std::string &shared_specs,
    const bool use_collision_volumes,
    const BedExcludeVolumeMode mode,
    const double printable_height)
{
    std::vector<BedExcludeRegion> regions;
    const double height = std::max(0.0, printable_height);
    // Legacy excluded areas remain a shared material/placement keep-out even
    // when collision volumes are configured. Collision volumes add constraints;
    // they do not silently remove the printer profile's established area.
    append_legacy_bed_exclude_regions(regions, legacy_points, height);
    if (use_collision_volumes && mode != BedExcludeVolumeMode::PerExtruder)
        append_bed_exclusion_volume_regions(regions, shared_specs, height);
    return regions;
}

static void project_bed_material_keepouts(std::vector<BedExcludeRegion> &regions, const ConfigBase &cfg)
{
    const auto *belt = cfg.option<ConfigOptionBool>("belt_printer");
    if (belt == nullptr || !belt->value)
        return;

    const auto *axis = cfg.option<ConfigOptionEnum<BeltRotationAxis>>("belt_slice_rotation");
    const auto *angle = cfg.option<ConfigOptionFloat>("belt_slice_rotation_angle");
    if (axis == nullptr || angle == nullptr)
        return;

    const auto tilt = BeltTransformPipeline::physical_tilt(axis->value, angle->value);
    const double cos_x = std::cos(Geometry::deg2rad(tilt.tilt_x_deg));
    const double cos_y = std::cos(Geometry::deg2rad(tilt.tilt_y_deg));
    // Resolve bed-surface coordinates once, before any placement or tower
    // consumer sees them. Collision volumes already use model coordinates.
    for (BedExcludeRegion &region : regions)
        if (!region.is_collision_volume())
            for (Point &point : region.polygon.points)
                point = Point(scale_(unscale<double>(point.x()) * cos_y), scale_(unscale<double>(point.y()) * cos_x));
}

static std::vector<BedExcludeRegion> resolve_bed_excluded_regions(
    const std::vector<BedExcludeRegion> &master_regions,
    const BedExcludeVolumeMode mode,
    const std::vector<std::string> &per_extruder_specs,
    const std::vector<Vec2d> &extruder_offsets,
    const size_t reference_extruder,
    const size_t extruder_id,
    const double printable_height)
{
    if (mode == BedExcludeVolumeMode::Shared)
        return master_regions;

    if (mode == BedExcludeVolumeMode::PerExtruder) {
        std::vector<BedExcludeRegion> regions = master_regions;
        if (extruder_id < per_extruder_specs.size())
            append_bed_exclusion_volume_regions(
                regions, per_extruder_specs[extruder_id], std::max(0.0, printable_height));
        return regions;
    }

    std::vector<BedExcludeRegion> regions = master_regions;
    if (extruder_id >= extruder_offsets.size() || extruder_offsets.empty())
        return regions;

    const size_t clamped_reference = std::min(reference_extruder, extruder_offsets.size() - 1);
    // A model-space point is emitted as model_position - extruder_offset. Therefore a
    // carriage/toolhead obstacle described through the reference nozzle appears in another
    // nozzle's model space translated by (other_offset - reference_offset).
    const Vec2d delta = extruder_offsets[extruder_id] - extruder_offsets[clamped_reference];
    const Point translation(scale_(delta.x()), scale_(delta.y()));
    for (BedExcludeRegion &region : regions) {
        // Toolhead-relative offsets apply only to opt-in collision volumes.
        // A legacy material keep-out is bed-fixed and shared by every nozzle.
        if (region.is_collision_volume())
            region.polygon.translate(translation);
    }
    return regions;
}

static size_t bed_exclusion_extruder_count(
    const size_t nozzle_count,
    const size_t offset_count,
    const size_t per_extruder_count)
{
    return std::max<size_t>(1, std::max({ nozzle_count, offset_count, per_extruder_count }));
}

static std::vector<BedExcludeRegion> flatten_bed_excluded_regions(
    const BedExcludeVolumeMode mode,
    std::vector<std::vector<BedExcludeRegion>> regions_by_extruder)
{
    if (regions_by_extruder.empty())
        return {};
    if (mode == BedExcludeVolumeMode::Shared)
        return std::move(regions_by_extruder.front());

    std::vector<BedExcludeRegion> flattened;
    // A shared legacy area is present in every resolved nozzle group so object
    // validation sees it for every tool. Flatten it only once, while retaining
    // every nozzle-specific collision volume.
    bool material_keepout_added = false;
    for (std::vector<BedExcludeRegion> &regions : regions_by_extruder) {
        for (BedExcludeRegion &region : regions) {
            if (!region.is_collision_volume()) {
                if (material_keepout_added)
                    continue;
                material_keepout_added = true;
            }
            flattened.emplace_back(std::move(region));
        }
    }
    return flattened;
}

} // namespace

int bed_exclusion_extruder_for_filament(
    const size_t filament_id, const std::vector<int> &configured_map, const FilamentMapMode map_mode,
    const bool filament_map_assigns_tools, const bool automatic_map_resolved, const size_t extruder_count)
{
    if (extruder_count == 0)
        return -1;

    const bool automatic = is_auto_filament_map_mode(map_mode);
    if (automatic && filament_map_assigns_tools && !automatic_map_resolved)
        return -1;

    // Where filament_map does not assign the tools, filament ids are tool ids,
    // and filament_map holds only the [1, 1, ...] grouping seed.
    if (automatic && !filament_map_assigns_tools && filament_id < extruder_count)
        return int(filament_id);

    if (filament_id < configured_map.size() && configured_map[filament_id] > 0 &&
        size_t(configured_map[filament_id]) <= extruder_count)
        return configured_map[filament_id] - 1;

    return filament_id < extruder_count ? int(filament_id) : -1;
}

std::vector<std::vector<BedExcludeRegion>> get_bed_excluded_regions_by_extruder(const DynamicPrintConfig &cfg)
{
    const ConfigOptionFloat *height_option = cfg.opt<ConfigOptionFloat>("printable_height");
    const double printable_height = height_option != nullptr ? height_option->value : 0.0;
    const ConfigOptionPoints *legacy_option = cfg.opt<ConfigOptionPoints>("bed_exclude_area");
    const ConfigOptionString *shared_option = cfg.opt<ConfigOptionString>("bed_exclude_volumes");
    const BedExcludeVolumeMode configured_mode = cfg.has("bed_exclude_volume_mode") ?
        cfg.opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode") : BedExcludeVolumeMode::Shared;
    const ConfigOptionStrings *per_extruder_option = cfg.opt<ConfigOptionStrings>("extruder_bed_exclude_volumes");
    const ConfigOptionPoints *offset_option = cfg.opt<ConfigOptionPoints>("extruder_offset");
    const ConfigOptionFloats *nozzle_option = cfg.opt<ConfigOptionFloats>("nozzle_diameter");
    const ConfigOptionInt *reference_option = cfg.opt<ConfigOptionInt>("master_extruder_id");

    const Pointfs legacy_points = legacy_option != nullptr ? legacy_option->values : Pointfs{};
    const std::string shared_specs = shared_option != nullptr ? shared_option->value : std::string{};
    const std::vector<std::string> per_extruder_specs = per_extruder_option != nullptr ? per_extruder_option->values : std::vector<std::string>{};
    const bool use_collision_volumes = collision_volumes_configured(shared_specs, configured_mode, per_extruder_specs);
    const BedExcludeVolumeMode active_mode = use_collision_volumes ? configured_mode : BedExcludeVolumeMode::Shared;
    std::vector<BedExcludeRegion> master_regions = parse_master_bed_excluded_regions(
        legacy_points, shared_specs, use_collision_volumes, active_mode, printable_height);
    project_bed_material_keepouts(master_regions, cfg);
    const std::vector<Vec2d> offsets = offset_option != nullptr ? offset_option->values : std::vector<Vec2d>{};
    const size_t count = bed_exclusion_extruder_count(
        nozzle_option != nullptr ? nozzle_option->size() : 0,
        offsets.size(), per_extruder_specs.size());
    const size_t reference = reference_option != nullptr && reference_option->value > 0 ? size_t(reference_option->value - 1) : 0;

    std::vector<std::vector<BedExcludeRegion>> result;
    result.reserve(count);
    for (size_t extruder_id = 0; extruder_id < count; ++extruder_id)
        result.emplace_back(resolve_bed_excluded_regions(master_regions, active_mode, per_extruder_specs, offsets, reference, extruder_id, printable_height));
    return result;
}

std::vector<std::vector<BedExcludeRegion>> get_bed_excluded_regions_by_extruder(const PrintConfig &cfg)
{
    const double printable_height = cfg.printable_height.value;
    const bool use_collision_volumes = collision_volumes_configured(
        cfg.bed_exclude_volumes.value, cfg.bed_exclude_volume_mode.value,
        cfg.extruder_bed_exclude_volumes.values);
    const BedExcludeVolumeMode active_mode = use_collision_volumes ?
        cfg.bed_exclude_volume_mode.value : BedExcludeVolumeMode::Shared;
    std::vector<BedExcludeRegion> master_regions = parse_master_bed_excluded_regions(
        cfg.bed_exclude_area.values, cfg.bed_exclude_volumes.value, use_collision_volumes,
        active_mode, printable_height);
    project_bed_material_keepouts(master_regions, cfg);
    const size_t count = bed_exclusion_extruder_count(
        cfg.nozzle_diameter.size(), cfg.extruder_offset.size(), cfg.extruder_bed_exclude_volumes.size());
    const size_t reference = cfg.master_extruder_id.value > 0 ? size_t(cfg.master_extruder_id.value - 1) : 0;

    std::vector<std::vector<BedExcludeRegion>> result;
    result.reserve(count);
    for (size_t extruder_id = 0; extruder_id < count; ++extruder_id) {
        result.emplace_back(resolve_bed_excluded_regions(
            master_regions, active_mode, cfg.extruder_bed_exclude_volumes.values,
            cfg.extruder_offset.values, reference, extruder_id, printable_height));
    }
    return result;
}

std::vector<BedExcludeRegion> get_bed_excluded_regions(const DynamicPrintConfig &cfg, const size_t extruder_id)
{
    std::vector<std::vector<BedExcludeRegion>> regions = get_bed_excluded_regions_by_extruder(cfg);
    return extruder_id < regions.size() ? std::move(regions[extruder_id]) : std::vector<BedExcludeRegion>{};
}

std::vector<BedExcludeRegion> get_bed_excluded_regions(const PrintConfig &cfg, const size_t extruder_id)
{
    std::vector<std::vector<BedExcludeRegion>> regions = get_bed_excluded_regions_by_extruder(cfg);
    return extruder_id < regions.size() ? std::move(regions[extruder_id]) : std::vector<BedExcludeRegion>{};
}

std::vector<BedExcludeRegion> get_bed_excluded_regions(const DynamicPrintConfig &cfg)
{
    return flatten_bed_excluded_regions(active_bed_exclude_volume_mode(cfg), get_bed_excluded_regions_by_extruder(cfg));
}

std::vector<BedExcludeRegion> get_bed_excluded_regions(const PrintConfig &cfg)
{
    return flatten_bed_excluded_regions(active_bed_exclude_volume_mode(cfg), get_bed_excluded_regions_by_extruder(cfg));
}

bool is_bed_exclusion_volume_syntax(const std::string &value)
{
    return looks_like_bed_exclusion_volume_syntax(value);
}

bool is_valid_bed_exclude_volumes_string(const std::string &value, const double printable_height)
{
    if (value.empty())
        return true;

    std::vector<std::string> specs;
    boost::split(specs, value, boost::is_any_of("|\n"));
    bool found_nonempty = false;
    for (std::string spec : specs) {
        boost::trim(spec);
        if (spec.empty())
            continue;
        found_nonempty = true;
        std::vector<BedExcludeRegion> parsed;
        append_bed_exclusion_volume_regions(parsed, spec, std::max(0.0, printable_height));
        if (parsed.size() != 1)
            return false;
    }
    return found_nonempty;
}

void append_bed_exclude_volumes(DynamicPrintConfig &config, const std::string &definition)
{
    if (definition.empty())
        return;

    const auto append = [&definition](const std::string &current) {
        return current.empty() ? definition : current + '|' + definition;
    };
    const BedExcludeVolumeMode mode = config.has("bed_exclude_volume_mode") ?
        config.opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode") : BedExcludeVolumeMode::Shared;
    if (mode == BedExcludeVolumeMode::PerExtruder) {
        const ConfigOptionStrings *current = config.option<ConfigOptionStrings>("extruder_bed_exclude_volumes");
        std::vector<std::string> definitions = current != nullptr ? current->values : std::vector<std::string>{};
        const ConfigOptionFloats *nozzles = config.option<ConfigOptionFloats>("nozzle_diameter");
        const size_t extruder_count = std::max<size_t>(1, nozzles != nullptr ? nozzles->size() : 0);
        definitions.resize(std::max(definitions.size(), extruder_count));
        for (size_t extruder_id = 0; extruder_id < extruder_count; ++extruder_id)
            definitions[extruder_id] = append(definitions[extruder_id]);
        config.set_key_value("extruder_bed_exclude_volumes", new ConfigOptionStrings(std::move(definitions)));
        return;
    }

    const ConfigOptionString *current = config.option<ConfigOptionString>("bed_exclude_volumes");
    config.set_key_value("bed_exclude_volumes", new ConfigOptionString(
        append(current != nullptr ? current->value : std::string{})));
}

bool has_bed_exclude_volumes(const DynamicPrintConfig &cfg)
{
    const ConfigOptionString *shared = cfg.opt<ConfigOptionString>("bed_exclude_volumes");
    const ConfigOptionStrings *per_extruder = cfg.opt<ConfigOptionStrings>("extruder_bed_exclude_volumes");
    const BedExcludeVolumeMode mode = cfg.has("bed_exclude_volume_mode") ?
        cfg.opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode") : BedExcludeVolumeMode::Shared;
    return collision_volumes_configured(
        shared != nullptr ? shared->value : std::string{}, mode,
        per_extruder != nullptr ? per_extruder->values : std::vector<std::string>{});
}

bool has_bed_exclude_volumes(const PrintConfig &cfg)
{
    return collision_volumes_configured(
        cfg.bed_exclude_volumes.value, cfg.bed_exclude_volume_mode.value,
        cfg.extruder_bed_exclude_volumes.values);
}

BedExcludeVolumeMode active_bed_exclude_volume_mode(const DynamicPrintConfig &cfg)
{
    if (!has_bed_exclude_volumes(cfg) || !cfg.has("bed_exclude_volume_mode"))
        return BedExcludeVolumeMode::Shared;
    return cfg.opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode");
}

BedExcludeVolumeMode active_bed_exclude_volume_mode(const PrintConfig &cfg)
{
    return has_bed_exclude_volumes(cfg) ? cfg.bed_exclude_volume_mode.value : BedExcludeVolumeMode::Shared;
}

Polygons get_bed_excluded_area(const PrintConfig& cfg)
{
    const std::vector<BedExcludeRegion> regions = get_bed_excluded_regions(cfg);
    Polygons excluded_polygons;
    excluded_polygons.reserve(regions.size());

    for (const BedExcludeRegion &region : regions) {
        if (region.has_z_range && region.z_min > EPSILON)
            continue;
        if (region.z_max <= EPSILON)
            continue;

        excluded_polygons.emplace_back(region.polygon);
    }

    return excluded_polygons;
}

Polygon get_bed_shape_with_excluded_area(const PrintConfig& cfg, bool use_share)
{
    Polygon bed_poly;
    bed_poly.points = get_bed_shape(cfg, use_share);


    Polygons exclude_polys = get_bed_excluded_area(cfg);
    auto tmp = diff({ bed_poly }, exclude_polys);
    if (!tmp.empty()) bed_poly = tmp[0];
    return bed_poly;
}
bool has_skirt(const DynamicPrintConfig& cfg)
{
    auto opt_skirt_height = cfg.option("skirt_height");
    auto opt_skirt_loops = cfg.option("skirt_loops");
    auto opt_draft_shield = cfg.option("draft_shield");
    return (opt_skirt_height && opt_skirt_height->getInt() > 0 && opt_skirt_loops && opt_skirt_loops->getInt() > 0)
        || (opt_draft_shield && opt_draft_shield->getInt() != dsDisabled);
}
float get_real_skirt_dist(const DynamicPrintConfig& cfg) {
    if (!has_skirt(cfg)) return 0.f;

    float dist = cfg.opt_float("skirt_distance");

    int loops = cfg.opt_int("skirt_loops");
    auto opt_draft_shield = cfg.option("draft_shield");
    if (opt_draft_shield && opt_draft_shield->getInt() != dsDisabled && loops == 0) {
        loops = 1;
    }

    float nozzle = 0.4f;
    auto* nd = cfg.opt<ConfigOptionFloats>("nozzle_diameter");
    if (nd && !nd->values.empty())
        nozzle = *std::max_element(nd->values.begin(), nd->values.end());

    // A line width can be a percent of the nozzle diameter.
    auto line_width = [&](const char *key) -> float {
        const ConfigOption *opt = cfg.option(key);
        if (const auto *width = dynamic_cast<const ConfigOptionFloatOrPercent *>(opt))
            return float(width->get_abs_value(nozzle));
        return opt ? float(opt->getFloat()) : 0.f;
    };
    float width = line_width("initial_layer_line_width");
    if (width <= 0.f) {
        width = line_width("line_width");
    }
    if (width <= 0.f) {
        width = nozzle;
    }

    return dist + loops * width;
}

static bool is_XL_printer(const std::string& printer_notes)
{
    return boost::algorithm::contains(printer_notes, "PRINTER_VENDOR_PRUSA3D")
        && boost::algorithm::contains(printer_notes, "PRINTER_MODEL_XL");
}

bool is_XL_printer(const DynamicPrintConfig &cfg)
{
    auto *printer_notes = cfg.opt<ConfigOptionString>("printer_notes");
    return printer_notes && is_XL_printer(printer_notes->value);
}

bool is_XL_printer(const PrintConfig &cfg)
{
    return is_XL_printer(cfg.printer_notes.value);
}
} // namespace Slic3r

#include <cereal/types/polymorphic.hpp>
CEREAL_REGISTER_TYPE(Slic3r::DynamicPrintConfig)
CEREAL_REGISTER_POLYMORPHIC_RELATION(Slic3r::DynamicConfig, Slic3r::DynamicPrintConfig)
