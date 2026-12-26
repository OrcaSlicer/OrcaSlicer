// Configuration store of Slic3r.
//
// The configuration store is either static or dynamic.
// DynamicPrintConfig is used mainly at the user interface. while the StaticPrintConfig is used
// during the slicing and the g-code generation.
//
// The classes derived from StaticPrintConfig form a following hierarchy.
//
// FullPrintConfig
//    PrintObjectConfig
//    PrintRegionConfig
//    PrintConfig
//        GCodeConfig
//

#ifndef slic3r_PrintConfig_hpp_
#define slic3r_PrintConfig_hpp_

#include "Point.hpp"
#include "libslic3r.h"
#include "CommonDefs.hpp"
#include "Config.hpp"
#include "Polygon.hpp"
#include <boost/container_hash/hash.hpp>
#include <algorithm>
#include <boost/preprocessor/facilities/empty.hpp>
#include <boost/preprocessor/punctuation/comma_if.hpp>
#include <boost/preprocessor/seq/for_each.hpp>
#include <boost/preprocessor/seq/for_each_i.hpp>
#include <boost/preprocessor/stringize.hpp>
#include <boost/preprocessor/tuple/elem.hpp>
#include <boost/preprocessor/tuple/to_seq.hpp>
#include <set>
#include <unordered_map>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <utility>
#include <cstddef>
#include <cassert>
#include <cstdint>
#include <cereal/access.hpp>
#include <cmath>
#include <cereal/specialize.hpp>
#include <stdexcept>

namespace Slic3r {

class DynamicPrintConfig;

enum GCodeFlavor : unsigned char {
    gcfMarlinLegacy, 
    gcfKlipper, 
    gcfRepRapFirmware, 
    gcfRepetier, 
    gcfMarlinFirmware, 
    gcfRepRapSprinter, 
    gcfTeacup, 
    gcfMakerWare, 
    gcfSailfish, 
    gcfMach3, 
    gcfMachinekit,
    gcfSmoothie, 
    gcfNoExtrusion
};

// How a filament is used across the model.
enum FilamentUsageType {
    SupportOnly,
    ModelOnly,
    Hybrid
};


enum class FuzzySkinType {
    None,
    External,
    Hole,
    All,
    AllWalls,
    Disabled_fuzzy,
};

enum class FuzzySkinMode {
    Displacement,
    Extrusion,
    Combined,
};

// ORCA: direction in which top_surface_expansion and bottom_surface_expansion grow their surfaces.
enum class TopSurfaceExpansionDirection {
    InwardAndOutward,
    Inward,
    Outward,
};

enum class CenterOfSurfacePattern {
    Each_Surface,
    Each_Model,
    Each_Assembly,
};

enum class NoiseType {
    Classic,
    Perlin,
    Billow,
    RidgedMulti,
    Voronoi,
    Ripple,
};

enum class WipeTowerType {
    Type1,
    Type2,
};

enum PrintHostType {
    htPrusaLink, htPrusaConnect, htOctoPrint, htDuet, htUltiMaker, htFlashAir, htAstroBox, htRepetier, htMKS, htESP3D, htCrealityPrint, htObico, htFlashforge, htSimplyPrint, htElegooLink, ht3DPrinterOS, htMoonraker
};

enum AuthorizationType {
    atKeyPassword, atUserPassword
};

enum InfillPattern : int {
    ipMonotonic, ipMonotonicLine,
    ipRectilinear, ipAlignedRectilinear, ipZigZag, ipCrossZag, ipLockedZag,
    ipLine, ipGrid,
    ipTriangles, ipStars,
    ipCubic, ipAdaptiveCubic, ipQuarterCubic, ipSupportCubic, ipLightning,
    ipHoneycomb, ip3DHoneycomb, ipLateralHoneycomb, ipLateralLattice,
    ipCrossHatch, ipTpmsD, ipTpmsFK, ipGyroid,
    ipConcentric, ipContourConcentric, ipSpiralInset, ipHilbertCurve, ipArchimedeanChords, ipOctagramSpiral,
    ipWave, ipWaveZigZag, ipOneWayRectilinear,
    ipSupportBase, ipConcentricInternal,
    ipCount,
    // Orca: no patterns of their own, but the one that suits each bridge, and that of the other external bridges.
    ipAuto, ipSame,
};

// Orca: Bridge patterns that spread from the supported edges, printed before the walls they hold.
inline bool is_wave_pattern(InfillPattern pattern) { return pattern == ipWave || pattern == ipWaveZigZag; }

// Orca: Surface patterns that the "global fill" options can fill in a single sweep across the holes.
inline bool is_global_fill_pattern(InfillPattern pattern)
{
    return pattern == ipMonotonicLine || pattern == ipRectilinear || pattern == ipAlignedRectilinear ||
           pattern == ipContourConcentric || pattern == ipArchimedeanChords || pattern == ipOctagramSpiral;
}

// Orca: Infill patterns that the "separated_infills" option can center on each connected body.
inline bool is_separable_infill_pattern(InfillPattern pattern)
{
    switch (pattern) {
    case ipMonotonic:
    case ipMonotonicLine:
    case ipRectilinear:
    case ipAlignedRectilinear:
    case ipZigZag:
    case ipCrossZag:
    case ipLockedZag:
    case ipLine:
    case ipGrid:
    case ipTriangles:
    case ipStars:          // tri-hexagon
    case ipCubic:
    case ipQuarterCubic:
    case ipHoneycomb:
    case ip3DHoneycomb:
    case ipLateralHoneycomb:
    case ipLateralLattice:
    case ipCrossHatch:
    case ipTpmsD:
    case ipTpmsFK:
    case ipGyroid:
    case ipHilbertCurve:
    case ipArchimedeanChords:
    case ipOctagramSpiral:
        return true;
    default:
        return false;
    }
}

// Orca: Infill patterns laid out by an octree, which each connected body always gets of its own.
inline bool is_octree_infill_pattern(InfillPattern pattern) { return pattern == ipAdaptiveCubic || pattern == ipSupportCubic; }
// Orca: Infill patterns graded by the "adaptive_infill_mode" option.
inline bool is_adaptive_infill_pattern(InfillPattern pattern) { return pattern == ipGyroid || pattern == ipTpmsD || pattern == ipTpmsFK; }

// Orca: whether the sparse infill lines run across each other or turn back where they cross.
enum class InfillStrategy {
    Default,
    Crossing,
    NonCrossing,
};

// Orca: Infill patterns whose lines can either cross or turn back at the crossings.
inline bool has_infill_strategy(InfillPattern pattern)
{
    switch (pattern) {
    case ipGrid:
    case ipTriangles:
    case ipStars:
    case ipCubic:
    case ipQuarterCubic:
    case ipAdaptiveCubic:
    case ipSupportCubic:
        return true;
    default:
        return false;
    }
}

// Orca: The default strategy crosses with a single line per infill wall and turns back with more.
inline bool is_non_crossing_strategy(InfillStrategy strategy, int multiline)
{
    return strategy == InfillStrategy::Default ? multiline > 1 : strategy == InfillStrategy::NonCrossing;
}

// Orca: Infill patterns that round their corners by the "sparse_infill_smooth_factor" option.
// Grid, Triangles, Tri-hexagon, Cubic and Quarter Cubic only do so with the non-crossing strategy;
// crossing makes them straight lines with nothing to round.
inline bool is_smoothable_infill_pattern(InfillPattern pattern, int multiline = 1, InfillStrategy strategy = InfillStrategy::Default)
{
    switch (pattern) {
    case ipHilbertCurve:
    case ipOctagramSpiral:
    case ipLightning:
    case ipHoneycomb:
    case ip3DHoneycomb:
    case ipConcentric:
    case ipCrossHatch:
        return true;
    case ipGrid:
    case ipTriangles:
    case ipStars:
    case ipCubic:
    case ipQuarterCubic:
        return is_non_crossing_strategy(strategy, multiline);
    default:
        return false;
    }
}

enum class IroningType {
    NoIroning,
    TopSurfaces,
    TopmostOnly,
    AllSolid,
    Count,
};

// Smallest usable ironing line spacing. Anything tighter yields an unprintable number of lines,
// and zero stops the fillers from making progress.
constexpr double IRONING_SPACING_MIN = 0.05;

//BBS
enum class WallInfillOrder {
    InnerOuterInfill,
    OuterInnerInfill,
    InfillInnerOuter,
    InfillOuterInner,
    InnerOuterInnerInfill,
    Count,
};

enum class BedTempFormula {
    btfFirstFilament,
    btfHighestTemp,
    count,
};

// Orca
enum class PowerLossRecoveryMode {
    PrinterConfiguration,
    Enable,
    Disable,
};

// Orca
enum class ArcFittingMode {
    Disabled,
    Enabled,
    SparseInfill,
};

// BBS
enum class WallSequence {
    InnerOuter,
    OuterInner,
    InnerOuterInner,
    Count,
};

// Orca
enum class WallDirection
{
    CounterClockwise,
    Clockwise,
    Count,
};

// IMEX: physical bed corner where tool T0 sits. Determines how tool indices
// map to bed zones (front = lower Y near operator, rear = higher Y).
enum class ImexToolLayout {
    FrontLeft,
    FrontRight,
    RearLeft,
    RearRight,
    Count,
};

// IMEX: color theme for the bed-zone visualization. Colorblind-friendly variants
// are provided for users with color-vision differences.
enum class ImexVizTheme {
    Standard,
    Deuteranopia,
    Tritanopia,
    HighContrast,
    Count,
};

// Orca: print order of surface fill loops/fragments for center-based fill patterns
// (Concentric, Archimedean Chords, Octagram Spiral).
enum class SurfaceFillOrder {
    Default,
    Outward,
    Inward,
    Count,
};

// Orca: what the adaptive infill density follows: the 3D shape of the object, or its 2D sections normal to an axis.
enum class AdaptiveInfillMode {
    Disabled,
    DistanceWarp,
    SmoothBlend,
    SteppedShells,
    Lobes,
    NormalZ,
    NormalY,
    NormalX,
    Count,
};

// Orca: how the adaptive infill density changes from the object surface to its deepest point.
enum class AdaptiveInfillGradient {
    Linear,
    Quadratic,
    Exponential,
};

//BBS
enum class PrintSequence {
    ByLayer,
    ByObject,
    ByDefault,
    Count,
};

enum class PrintOrder
{
    Default,
    AsObjectList,
    BestOfStrategies,    // run all custom strategies, pick the shortest total path
    Snake,               // snake-like row traversal (back-and-forth) + 2-opt
    Count,
};

enum class SlicingMode
{
    // Regular, applying pftNonZero rule when creating ExPolygons.
    Regular,
    // Compatible with 3DLabPrint models, applying pftEvenOdd rule when creating ExPolygons.
    EvenOdd,
    // Orienting all contours CCW, thus closing all holes.
    CloseHoles,
};

// Axis around which the mesh is rotated before slicing, when
// `belt_slice_rotation` is set.  None disables the rotation stage.  This is the
// single "belt tilt" axis: it drives both the pre-slice mesh rotation and the
// post-slice machine-frame transform (shear + scale derived from the tilt angle).
enum class BeltRotationAxis
{
    None = 0,
    X    = 1,
    Y    = 2,
    Z    = 3,
};

enum class RemapAxis
{
    PosX = 0, PosY = 1, PosZ = 2,
    NegX = 3, NegY = 4, NegZ = 5,
    RevX = 6, RevY = 7, RevZ = 8,  // Reversed: max - pos
};

enum SupportMaterialPattern {
    smpDefault,
    smpRectilinear, smpRectilinearGrid, smpHoneycomb,
    smpLightning,
    smpNone,
};

enum SupportMaterialStyle {
    smsDefault, smsGrid, smsSnug, smsTreeOrganic, smsTreeSlim, smsTreeStrong, smsTreeHybrid,
};

enum LongRectrationLevel
{
    Disabled=0,
    EnableMachine,
    EnableFilament
};

enum SupportMaterialInterfacePattern {
    smipAuto, smipRectilinear, smipConcentric, smipSpiralInset, smipRectilinearInterlaced, smipGrid
};

// BBS
enum SupportType {
    stNormalAuto, stTreeAuto, stNormal, stTree
};
inline bool is_tree(SupportType stype)
{
    return std::set<SupportType>{stTreeAuto, stTree}.count(stype) != 0;
};
inline bool is_tree_slim(SupportType type, SupportMaterialStyle style)
{
    return is_tree(type) && style==smsTreeSlim;
};
inline bool is_auto(SupportType stype)
{
    return std::set<SupportType>{stNormalAuto, stTreeAuto}.count(stype) != 0;
};

enum SeamPosition {
    spNearest, spAligned, spAlignedBack, spRear, spRandom
};

// Orca
enum class SeamScarfType {
    None,
    External,
    All,
};

// Orca
enum EnsureVerticalShellThickness {
    evstNone,
    evstCriticalOnly,
    evstModerate,
    evstAll,
};

//Orca
enum InternalBridgeFilter {
    ibfDisabled, ibfLimited, ibfNofilter
};

//Orca
enum EnableExtraBridgeLayer {
    eblDisabled, eblExternalBridgeOnly, eblInternalBridgeOnly, eblApplyToAll
};

//Orca
enum GapFillTarget {
     gftEverywhere, gftTopBottom, gftNowhere
 };


enum LiftType {
    NormalLift,
    SpiralLift,
    SlopeLift
};

enum SLAMaterial {
    slamTough,
    slamFlex,
    slamCasting,
    slamDental,
    slamHeatResistant,
};

enum SLADisplayOrientation {
    sladoLandscape,
    sladoPortrait
};

enum SLAPillarConnectionMode {
    slapcmZigZag,
    slapcmCross,
    slapcmDynamic
};

enum BrimType {
    btAutoBrim,  // BBS
    btEar, // Orca
    btPainted,  // BBS
    btOuterOnly,
    btInnerOnly,
    btOuterAndInner,
    btNoBrim,
    // Belt printers: brim only where the part first touches the belt, nothing after
    // that.  Appended last so no existing value shifts.  On a non-belt printer this
    // has no meaning and behaves as btOuterOnly.
    btLeadingEdgeOnly,
};

enum TimelapseType : int {
    tlTraditional = 0,
    tlSmooth
};

// Which pair of opposite prime tower walls the diagonal side scrape runs on.
enum SideScrapeFace : int {
    sssfLeftRight = 0,
    sssfFrontBack
};

enum SkirtType {
    stCombined, stPerObject
};

enum DraftShield {
    dsDisabled, dsEnabled
};

enum class PerimeterGeneratorType
{
    // Classic perimeter generator using Clipper offsets with constant extrusion width.
    Classic,
    // Perimeter generator with variable extrusion width based on the paper
    // "A framework for adaptive width control of dense contour-parallel toolpaths in fused deposition modeling" ported from Cura.
    Arachne
};

enum class ToolChangeOrderingType
{
    Default,
    Cyclic,
};

// BBS
enum OverhangFanThreshold {
    Overhang_threshold_none = 0,
    Overhang_threshold_1_4,
    Overhang_threshold_2_4,
    Overhang_threshold_3_4,
    Overhang_threshold_4_4,
    Overhang_threshold_bridge
};

// BBS
enum BedType {
    btDefault = 0,
    btPC,
    btEP,
    btPEI,
    btPTE,
    btPCT,
    btSuperTack,
    btCount
};

enum class ExtruderOnlyAreaType:unsigned char {
    btNoArea= 0,
    Engilish,
    Chinese,
    btAreaCount
};

// BBS
enum LayerSeq {
    flsAuto,
    flsCustomize
};

enum FanDirection {
    fdUndefine = 0,
    fdLeft,
    fdRight,
    fdBoth
};

static std::unordered_map<NozzleType, std::string>NozzleTypeEumnToStr = {
    {NozzleType::ntUndefine,        "undefine"},
    {NozzleType::ntHardenedSteel,   "hardened_steel"},
    {NozzleType::ntStainlessSteel,  "stainless_steel"},
    {NozzleType::ntTungstenCarbide, "tungsten_carbide"},
    {NozzleType::ntBrass,           "brass"},
    {NozzleType::ntE3D,             "E3D"}
};

static std::unordered_map<std::string, NozzleType>NozzleTypeStrToEumn = {
    {"undefine", NozzleType::ntUndefine},
    {"hardened_steel", NozzleType::ntHardenedSteel},
    {"stainless_steel", NozzleType::ntStainlessSteel},
    {"tungsten_carbide", NozzleType::ntTungstenCarbide},
    {"brass", NozzleType::ntBrass},
    {"E3D", NozzleType::ntE3D}
};

// BBS
enum PrinterStructure {
    psUndefine=0,
    psCoreXY,
    psI3,
    psHbot,
    psDelta
};

enum class InputShaperType : unsigned char {
    Default = 0,
    MZV,
    ZV,
    ZVD,
    ZVDD,
    ZVDDD,
    EI,
    EI2,
    TwoHumpEI,
    EI3,
    ThreeHumpEI,
    DAA,
    Disable
};

// BBS
enum ZHopType {
    zhtAuto = 0,
    zhtNormal,
    zhtSlope,
    zhtSpiral,
    zhtCount
};

enum RetractLiftEnforceType {
    rletAllSurfaces = 0,
    rletTopOnly,
    rletBottomOnly,
    rletTopAndBottom
};

enum class GCodeThumbnailsFormat {
    PNG, JPG, QOI, BTT_TFT, ColPic
};

enum CounterboreHoleBridgingOption {
    chbNone, chbBridges, chbFilled
};

// Pair of opposite prime tower walls the side scrape runs on.
enum SideScrapeFace : int {
    sssfLeftRight = 0,
    sssfFrontBack
};

 enum WipeTowerWallType {
     wtwRectangle = 0,
     wtwCone,
     wtwRib
 };

// BBS
enum ExtruderType {
    etDirectDrive = 0,
    etBowden,
    etMaxExtruderType = etBowden
};

enum NozzleVolumeType {
    nvtStandard = 0,
    nvtHighFlow,
    nvtHybrid,       // extruder holds a mix of Standard and High Flow sub-nozzles; selectable only for extruders
                     // with more than one sub-nozzle (extruder_max_nozzle_count > 1); matched as Standard for
                     // preset lookup and never emitted in profile variant strings
    nvtTPUHighFlow,  // physical variant, used on H2D/H2DP 0.4 nozzles only
    nvtTPU285 = 4,   // physical variant: dedicated 2.85mm TPU hotend (H3C). Matches BambuStudio's numbering.
    nvtE3DHighFlow = 5, // physical variant, E3D high-flow hotend on 0.4/0.6 nozzles
    nvtExtraHighFlow = 6, // Orca: physical variant with no BambuStudio or device counterpart; only profiles name it
    // Integer values are serialized as raw ints in 3mf plate metadata and device MQTT, so they MUST stay stable.
    nvtMaxNozzleVolumeType = nvtExtraHighFlow
};

enum FilamentMapMode {
    fmmAutoForFlush,
    fmmAutoForMatch,
    fmmManual,
    fmmNozzleManual, // Fully-manual filament->physical-nozzle mapping (filament_nozzle_map). Kept ordered right after fmmManual so every `< fmmManual` "is-auto" check stays correct.
    fmmDefault
};

// Defines how bed exclusion volumes are resolved for printers with multiple
// independently positioned nozzles/toolheads.
enum class BedExcludeVolumeMode {
    Shared = 0,
    ToolheadOffset,
    PerExtruder
};

// All auto modes are ordered before fmmManual (see the enum ordering note above).
inline bool is_auto_filament_map_mode(FilamentMapMode mode) {
    return mode < fmmManual;
}

// Dual-extruder purge control. Default reproduces the current
// per-extruder flush_multiplier + filament_prime_volume behaviour, so absent/default is inert.
//   Saving -> reduce prime volume to 15 mm3;  Fast -> use flush_multiplier_fast + filament_flush_temp_fast.
enum PrimeVolumeMode {
    pvmDefault = 0,
    pvmSaving,
    pvmFast
};

extern std::string get_extruder_variant_string(ExtruderType extruder_type, NozzleVolumeType nozzle_volume_type);

// The variant index a value is taken from: in a variant list paired with its 1-based extruder or
// filament ids, the variant with the same variant string and id, else that id's first variant, else -1.
// variant_id_1based < 0 or empty variant_ids_1based match any id. A list without variant strings has
// one variant per id, and one with neither variant strings nor ids has a single variant.
extern int find_variant_index(const std::string& variant, int variant_id_1based, const std::vector<std::string>& variant_list, const std::vector<int>& variant_ids_1based);
// find_variant_index for every variant of a list paired with its ids, into from_variants/from_ids.
// A variant past the end of a shorter id list has no id and gets -1.
extern std::vector<int> map_variant_indices(const std::vector<std::string>& variants, const std::vector<int>& ids,
                                            const std::vector<std::string>& from_variants, const std::vector<int>& from_ids);

// Variant index lookup: scans a variant list (paired with its 1-based extruder/filament ids) for the
// entry matching the given extruder/volume type and id, as find_variant_index. Returns 0 when the id
// has no variant.
extern int get_config_index_base(NozzleVolumeType volume_type, ExtruderType extruder_type, int variant_id_1based, const std::vector<std::string>& variant_list, const std::vector<int>& variant_ids_1based);
// Any extruder carries more than one nozzle (extruder_max_nozzle_count > 1: H2C, H3C). A nil entry counts as one
// nozzle: nullable ints store nil as INT_MAX, which would otherwise pass the > 1 test.
extern bool has_multi_nozzle_extruder(const std::vector<int> &max_nozzle_counts);
// The same for a config's extruder_max_nozzle_count; false where the config lacks it.
extern bool has_multi_nozzle_extruder(const ConfigBase &config);

static std::set<NozzleVolumeType> get_valid_nozzle_volume_type() {
    std::set<NozzleVolumeType> type;
    for (int i = 0; i <= nvtMaxNozzleVolumeType; ++i) {
        auto t = static_cast<NozzleVolumeType>(i);
        // Hybrid is not a physical nozzle variant: presets never define it, so it must not
        // produce a variant string.
        if (t == nvtHybrid) continue;
        type.insert(t);
    }
    return type;
}

// The nozzle volume types the given extruder physically provides, as declared by the printer
// profile's extruder_variant_list. An empty set means the profile could not be read and must be
// treated as "unknown", not as "none". nvtHybrid is never reported: it describes an extruder
// holding a mix of nozzles, not a nozzle the profile can offer.
extern std::set<NozzleVolumeType> get_extruder_supported_nozzle_volume_types(const ConfigBase &printer_config, int extruder_id);
extern std::set<NozzleVolumeType> get_configured_nozzle_volume_types(const ConfigBase &config);

// default_nozzle_volume_type holds 1 value, one per extruder, or one per rack slot (all slots of extruder 0,
// then extruder 1, ...; e.g. the H3C's 9 slots with a TPU285 hotend). These read it in any of those shapes.
// Ported from BambuStudio.
// The default nozzle volume type of every rack slot of the extruder (one entry when it has no rack).
extern std::vector<NozzleVolumeType> get_default_nozzle_volume_slots(const ConfigBase &config, int extruder_id);
// The extruder's slot defaults collapsed to one type: uniform -> that type, mixed -> Hybrid.
extern NozzleVolumeType get_extruder_default_nozzle_volume_type(const ConfigBase &config, int extruder_id);
// get_extruder_default_nozzle_volume_type for every extruder, as the per-extruder nozzle_volume_type values.
extern std::vector<int> get_default_nozzle_volume_types_per_extruder(const ConfigBase &config);

// Multi nozzle diameter mode (project option multi_nozzle_diameter_mode). Ported from BambuStudio.
extern bool multi_nozzle_diameter_mode_enabled(const ConfigOptionResolver &config);
// A mixed filament slot prints with the nozzle its components share: copy that size into its filament_diameter_map
// entry, or clear the entry when the components differ or are not sized. Ported from BambuStudio.
extern void sync_mixed_filament_nozzle_diameters(DynamicPrintConfig &config);
// One extruder carrying a rack of hotends that each act as an extruder (H3C).
extern bool is_single_ext_multi_nozzle(const ConfigBase &config);
// The rack slot of the AMS-fed hotend when an AMS is connected, -1 otherwise (see ams_nozzle_idx).
extern int get_effective_ams_nozzle_idx(const ConfigBase &config);
// Diameter the process preset was authored for: the printer variant, else the first nozzle_diameter.
extern double primary_nozzle_diameter(const ConfigBase &config);
// Diameter the object layer grid is anchored to: 0.2 in multi nozzle diameter mode, otherwise the primary
// diameter, so slicing without the mode stays bit-identical.
extern double layer_grid_nozzle_diameter(const ConfigBase &config);
// How many object layers the preset's layer height is cut into, round(primary / grid). 1 without the mode.
extern int layer_grid_subdivision(const ConfigBase &config);
// Multi nozzle diameter: per-size defaults that replace the preset value for the standard nozzle sizes
// (0.2 / 0.4 / 0.6 / 0.8). Any other size keeps the preset value. Shell layer counts are per band; callers
// multiply them by the band size. Ported from BambuStudio.
extern int    multi_nozzle_wall_loops(double nozzle_diameter, int preset_value);
extern int    multi_nozzle_top_shell_layers(double nozzle_diameter, int preset_value);
extern double multi_nozzle_top_shell_thickness(double nozzle_diameter, double preset_value);
extern int    multi_nozzle_bottom_shell_layers(double nozzle_diameter, int preset_value);
extern double multi_nozzle_bottom_shell_thickness(double nozzle_diameter, double preset_value);
extern double multi_nozzle_support_z_distance(double nozzle_diameter, double preset_value);
extern double multi_nozzle_retraction_length(double nozzle_diameter, double preset_value);
extern double multi_nozzle_ironing_inset(double nozzle_diameter, double preset_value);
// Prime tower: a 0.2 mm nozzle uses a 0.4 mm line, 0.4 / 0.6 / 0.8 mm keep 0.8 mm; a ramming width of 0 keeps the
// built-in ramming-width table.
extern double multi_nozzle_prime_tower_line_width(double nozzle_diameter, double preset_value);
extern double multi_nozzle_prime_tower_ramming_line_width(double nozzle_diameter, double preset_value);
extern double multi_nozzle_prime_tower_feedrate_factor(double nozzle_diameter, double preset_value);

// Multi nozzle diameter: a per-slot rack for a single-extruder hotend rack (H3C) that carries the nozzle sizes
// the filaments ask for, used when no printer sync supplied the real rack. Slot 0 is the AMS-fed hotend and
// holds every filament of the most used size; every other filament gets a hotend of its own size. Slots keep
// their default volume type (a TPU285 slot stays TPU285 and is not given another size). Empty when the
// printer has no hotend rack.
struct MultiNozzleRackSlots
{
    std::vector<int>    counts;       // extruder_nozzle_count
    std::vector<int>    volume_types; // extruder_nozzle_volume_type, one per slot
    std::vector<double> diameters;    // extruder_nozzle_diameter, one per slot
    std::vector<int>    slots;        // extruder_nozzle_slot, one per slot; empty when the slots are dense
};
extern MultiNozzleRackSlots build_multi_nozzle_rack_for_filaments(const ConfigBase &printer_config, const std::vector<double> &filament_sizes);
// Whether the per-slot diameter list describes every installed nozzle, so it can be trusted over
// the per-extruder nozzle_diameter.
extern bool has_authoritative_per_slot_nozzle_diameters(bool handle_hotend_as_extruder, const std::vector<int> &slot_counts,
                                                        const std::vector<double> &slot_diameters);
std::string get_nozzle_volume_type_string(NozzleVolumeType nozzle_volume_type);

static std::string bed_type_to_gcode_string(const BedType type)
{
    std::string type_str;

    switch (type) {
    case btSuperTack:
        type_str = "supertack_plate";
        break;
    case btPC:
        type_str = "cool_plate";
        break;
    case btPCT:
        type_str = "textured_cool_plate";
        break;
    case btEP:
        type_str = "eng_plate";
        break;
    case btPEI:
        type_str = "hot_plate";
        break;
    case btPTE:
        type_str = "textured_plate";
        break;
    default:
        type_str = "unknown";
        break;
    }

    return type_str;
}

static std::string get_bed_temp_key(const BedType type)
{
    if (type == btSuperTack)
        return "supertack_plate_temp";

    if (type == btPC)
        return "cool_plate_temp";

    if (type == btPCT)
        return "textured_cool_plate_temp";

    if (type == btEP)
        return "eng_plate_temp";

    if (type == btPEI)
        return "hot_plate_temp";

    if (type == btPTE)
        return "textured_plate_temp";

    return "";
}

static std::string get_bed_temp_1st_layer_key(const BedType type)
{
    if (type == btSuperTack)
        return "supertack_plate_temp_initial_layer";

    if (type == btPC)
        return "cool_plate_temp_initial_layer";

    if (type == btPCT)
        return "textured_cool_plate_temp_initial_layer";

    if (type == btEP)
        return "eng_plate_temp_initial_layer";

    if (type == btPEI)
        return "hot_plate_temp_initial_layer";

    if (type == btPTE)
        return "textured_plate_temp_initial_layer";

    return "";
}

extern const std::vector<std::string> filament_extruder_override_keys;
// Full override-key check incl. filament_retract_length_nc (defined outside the generator list).
extern bool is_filament_extruder_override_key(const std::string &opt_key);

// for parse extruder_ams_count
extern std::vector<std::map<int, int>> get_extruder_ams_count(const std::vector<std::string> &strs);
extern std::vector<std::string> save_extruder_ams_count_to_string(const std::vector<std::map<int, int>> &extruder_ams_count);
// Rack slot of the AMS-fed nozzle (Bambu Studio's get_effective_ams_nozzle_idx), or -1 when the printer is not a rack
// printer, has no nozzle in that slot or has no AMS connected.
extern int get_effective_ams_nozzle_idx(const ConfigBase &config);

// maps a full extruder variant string (e.g. "Direct Drive High Flow") to its NozzleVolumeType; nvtHybrid if unparsable
extern NozzleVolumeType convert_to_nvt_type(const std::string& variant_str);
extern bool is_nozzle_printable_for_filament(NozzleVolumeType machine_nvt, const std::vector<std::string>& filament_variants, bool variants_are_complete);
extern NozzleVolumeType legacy_fallback_nozzle_volume_type(NozzleVolumeType nozzle_volume_type);

// for parse extruder_nozzle_stats (per-extruder physical nozzle inventory by volume type)
extern std::vector<std::map<NozzleVolumeType, int>> get_extruder_nozzle_stats(const std::vector<std::string> &strs);
extern std::vector<std::string> save_extruder_nozzle_stats_to_string(const std::vector<std::map<NozzleVolumeType, int>> &extruder_nozzle_stats);

#define CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(NAME) \
    template<> const t_config_enum_names& ConfigOptionEnum<NAME>::get_enum_names(); \
    template<> const t_config_enum_values& ConfigOptionEnum<NAME>::get_enum_values();

CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PrinterTechnology)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(GCodeFlavor)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(FuzzySkinMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(TopSurfaceExpansionDirection)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(WipeTowerType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(NoiseType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(InfillPattern)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(IroningType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SlicingMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(BeltRotationAxis)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(RemapAxis)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialPattern)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialStyle)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportMaterialInterfacePattern)
// BBS
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SupportType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SeamPosition)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SeamScarfType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SLADisplayOrientation)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SLAPillarConnectionMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(BrimType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(TimelapseType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SideScrapeFace)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(BedType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SkirtType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(InputShaperType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(DraftShield)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ForwardCompatibilitySubstitutionRule)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(GCodeThumbnailsFormat)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(CounterboreHoleBridgingOption)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PrintHostType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(AuthorizationType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(WipeTowerWallType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SideScrapeFace)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PerimeterGeneratorType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ToolChangeOrderingType)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(PowerLossRecoveryMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(ArcFittingMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(SurfaceFillOrder)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(InfillStrategy)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(AdaptiveInfillMode)
CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS(AdaptiveInfillGradient)

#undef CONFIG_OPTION_ENUM_DECLARE_STATIC_MAPS

// Defines each and every configuration option of Slic3r, including the properties of the GUI dialogs.
// Does not store the actual values, but defines default values.
class PrintConfigDef : public ConfigDef
{
public:
    PrintConfigDef();

    static void handle_legacy(t_config_option_key &opt_key, std::string &value);
    static void handle_legacy_composite(DynamicPrintConfig &config);

    // Array options growing with the number of extruders
    const std::vector<std::string>& extruder_option_keys() const { return m_extruder_option_keys; }
    // Options defining the extruder retract properties. These keys are sorted lexicographically.
    // The extruder retract keys could be overidden by the same values defined at the Filament level
    // (then the key is further prefixed with the "filament_" prefix).
    const std::vector<std::string>& extruder_retract_keys() const { return m_extruder_retract_keys; }

private:
    void init_common_params();
    void init_fff_params();
    void init_extruder_option_keys();
    void init_sla_params();

    std::vector<std::string>    m_extruder_option_keys;
    std::vector<std::string>    m_extruder_retract_keys;
};

// The one and only global definition of SLic3r configuration options.
// This definition is constant.
extern const PrintConfigDef print_config_def;

class StaticPrintConfig;

// Minimum object distance for arrangement, based on printer technology.
double min_object_distance(const ConfigBase &cfg);

// Whether any value is set, a nil value included.
template<bool NULLABLE> bool any_enabled(const ConfigOptionBoolsTempl<NULLABLE> &option)
{
    return std::any_of(option.values.begin(), option.values.end(), [](unsigned char enabled) { return enabled != 0; });
}

// One (extruder type x nozzle volume type) parameter variant a filament prints through, plus a
// representative physical extruder observed using it. Ordering (and set-dedup identity) covers
// the variant pair only, so the same variant reached through two extruders keeps one config slot.
struct FilamentVariantUse
{
    ExtruderType     extruder_type{etDirectDrive};
    NozzleVolumeType nozzle_volume_type{nvtStandard};
    int              extruder_id{0}; // 0-based, first extruder seen using this variant

    bool operator<(const FilamentVariantUse &other) const
    {
        if (extruder_type != other.extruder_type)
            return extruder_type < other.extruder_type;
        return nozzle_volume_type < other.nozzle_volume_type;
    }
};

// Slic3r dynamic configuration, used to override the configuration
// per object, per modification volume or per printing material.
// The dynamic configuration is also used to store user modifications of the print global parameters,
// so the modified configuration values may be diffed against the active configuration
// to invalidate the proper slicing resp. g-code generation processing steps.
class DynamicPrintConfig : public DynamicConfig
{
public:
    DynamicPrintConfig() {}
    DynamicPrintConfig(const DynamicPrintConfig &rhs) : DynamicConfig(rhs) {}
    DynamicPrintConfig(DynamicPrintConfig &&rhs) noexcept : DynamicConfig(std::move(rhs)) {}
    explicit DynamicPrintConfig(const StaticPrintConfig &rhs);
    explicit DynamicPrintConfig(const ConfigBase &rhs) : DynamicConfig(rhs) {}

    DynamicPrintConfig& operator=(const DynamicPrintConfig &rhs) { DynamicConfig::operator=(rhs); return *this; }
    DynamicPrintConfig& operator=(DynamicPrintConfig &&rhs) noexcept { DynamicConfig::operator=(std::move(rhs)); return *this; }

    static DynamicPrintConfig  full_print_config();
    static DynamicPrintConfig* new_from_defaults_keys(const std::vector<std::string> &keys);

    // Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here.
    const ConfigDef*    def() const override { return &print_config_def; }

    void                normalize_fdm(int used_filaments = 0);
    void                normalize_fdm_1();
    //return the changed param set
    t_config_option_keys normalize_fdm_2(int num_objects, int used_filaments = 0);

    // Orca: resize every per-N vector option to exactly the length its cardinality implies.
    // Called at the slicer boundary (after variant expansion) so all counts are final.
    void                enforce_cardinality();

    // Size the empty options the variant expansion reads through get_at() before it runs. Touches only
    // empty options, so a config that has none is unchanged.
    void                size_empty_expansion_inputs();

    // Give the flush matrix and the flush multiplier the shape the slice reads them with: one filaments x filaments
    // block per nozzle and one multiplier per nozzle. A single-filament config is left alone unless the matrix has
    // fewer cells than nozzles, since it purges nothing. Returns the keys it rewrote.
    t_config_option_keys size_flush_volumes_matrix();

    // Orca: load-time subset of enforce_cardinality - sizes only the plain per-filament options (their count is
    // known before variant expansion). Called from Preset::normalize at preset load.
    void                enforce_per_filament_cardinality();

    size_t              get_parameter_size(const std::string& param_name, size_t extruder_nums);
    void                set_num_extruders(unsigned int num_extruders);

    //BBS
    // Validate the PrintConfig. Returns an empty string on success, otherwise an error message is returned.
    std::map<std::string, std::string>         validate(bool under_cli = false);

    // Verify whether the opt_key has not been obsoleted or renamed.
    // Both opt_key and value may be modified by handle_legacy().
    // If the opt_key is no more valid in this version of Slic3r, opt_key is cleared by handle_legacy().
    // handle_legacy() is called internally by set_deserialize().
    void                handle_legacy(t_config_option_key &opt_key, std::string &value) const override
        { PrintConfigDef::handle_legacy(opt_key, value); }

    // Called after a config is loaded as a whole.
    // Perform composite conversions, for example merging multiple keys into one key.
    // For conversion of single options, the handle_legacy() method above is called.
    void                handle_legacy_composite() override
        { PrintConfigDef::handle_legacy_composite(*this); }

    //BBS special case Support G/ Support W
    std::string get_filament_type(std::string &displayed_filament_type, int id = 0);

    //BBS
    bool is_using_different_extruders();
    bool support_different_extruders(int& extruder_count) const;
    // Whether any filament defines more than one variant (filament_extruder_variant longer than
    // filament_diameter). Its variants then have to be resolved even on a printer with a single
    // extruder variant, which picks the filament's variant of the same variant string.
    bool has_multi_variant_filament() const;
    // Counts the config slots of a printer: one per (extruder x nozzle volume type) as described by
    // extruder_nozzle_stats, or simply one per extruder when the stats are absent/mismatched. A Hybrid
    // extruder the stats give no types takes those of its default_nozzle_volume_type, and a Hybrid one-tool
    // rack takes those of the nozzles the topology lists as installed.
    // Fills nozzle_volume_types with each extruder's volume types in ascending enum order.
    int get_extruder_nozzle_volume_count(int extruder_count, std::vector<std::vector<NozzleVolumeType>>& nozzle_volume_types) const;
    int get_index_for_extruder(int extruder_or_filament_id, std::string id_name, ExtruderType extruder_type, NozzleVolumeType nozzle_volume_type, std::string variant_name, unsigned int stride = 1) const;
    std::vector<int> update_values_to_printer_extruders(DynamicPrintConfig& printer_config, int extruder_count, int extruder_nozzle_volume_count, std::vector<std::vector<NozzleVolumeType>>& nv_types,
        std::set<std::string>& key_set, std::string id_name, std::string variant_name, unsigned int stride = 1, unsigned int extruder_id = 0, NozzleVolumeType filament_nvt = nvtStandard);
    void update_values_to_printer_extruders_for_multiple_filaments(DynamicPrintConfig& printer_config, int extruder_count, int extruder_nozzle_volume_count, std::set<std::string>& key_set, std::string id_name, std::string variant_name);
    // Rebuilds the per-slot filament arrays from a per-layer grouping outcome: a filament that
    // prints through several (extruder x nozzle volume type) variants keeps one slot per variant
    // (unlike the single-slot rebuild above), so layer-aware consumers can resolve the slot the
    // current layer actually prints with. Filaments absent from filament_variant_uses keep a
    // single slot resolved from filament_map / filament_volume_map. When slot_machine_indices is
    // non-null it receives one machine-variant slot index per output slot (the nil-value fallback
    // keying for the extruder retract overrides; a per-filament map cannot index expanded arrays).
    void update_filament_config_values_for_multiple_extruders(DynamicPrintConfig& printer_config,
        const std::unordered_map<int, std::vector<FilamentVariantUse>>& filament_variant_uses,
        int extruder_count, int extruder_nozzle_volume_count,
        std::set<std::string>& key_set, std::string id_name, std::string variant_name,
        std::vector<int>* slot_machine_indices = nullptr);

    void update_non_diff_values_to_base_config(DynamicPrintConfig& new_config, const t_config_option_keys& keys, const std::set<std::string>& different_keys, std::string extruder_id_name, std::string extruder_variant_name,
        std::set<std::string>& key_set1, std::set<std::string>& key_set2);
    void update_diff_values_to_child_config(DynamicPrintConfig& new_config, std::string extruder_id_name, std::string extruder_variant_name, std::set<std::string>& key_set1, std::set<std::string>& key_set2);

    int update_values_from_single_to_multi(DynamicPrintConfig& multi_config, std::set<std::string>& key_set, std::string id_name, std::string variant_name);
    int update_values_from_multi_to_multi(DynamicPrintConfig& new_config, std::set<std::string>& key_set, std::string id_name, std::string variant_name, std::vector<std::string>& extruder_variants);

    //int update_values_from_single_to_multi_2(DynamicPrintConfig& multi_config, std::set<std::string>& key_set);
    //int update_values_from_multi_to_single_2(std::set<std::string>& key_set);

    int update_values_from_multi_to_multi_2(const std::vector<std::string>& src_extruder_variants, const std::vector<std::string>& dst_extruder_variants, const DynamicPrintConfig& dst_config, const std::set<std::string>& key_sets);

public:
    // query filament
    std::string get_filament_vendor() const;
    std::string get_filament_type() const;
};
extern std::set<std::string> printer_extruder_options;
extern std::set<std::string> print_options_with_variant;
extern std::set<std::string> filament_options_with_variant;
extern std::set<std::string> printer_options_with_variant_1;
extern std::set<std::string> printer_options_with_variant_2;
extern std::set<std::string> empty_options;

void set_variant_override(ConfigOptionVectorBase &target, const ConfigOptionVectorBase &source,
                          const std::vector<int> &variant_index, int stride = 1);

// Orca: lays every filament_options_with_variant option out one value per filament variant, as
// filament_self_index maps the variants to filaments. An option holding one value per filament, or a
// single value, gives every variant of a filament that filament's value; other lengths are left alone.
void normalize_filament_values_to_variants(DynamicPrintConfig &config);

// Orca: names the filament_extruder_variant column of each filament when filament_self_index numbers one
// column per filament. A project saved before filament variants has no variant list of its own, so every
// filament after the first has no column and resolves to filament 1's in get_config_index_base.
void ensure_filament_variant_columns(DynamicPrintConfig &config, size_t filament_count);

extern std::set<std::string> filament_dev_options;

// Orca: a filament_dev_options option holds several values per filament, and how many is up to the
// filament preset, so one filament's values cannot be replaced in place. This rebuilds each option from
// filament_configs, one config per filament in slot order, as the filaments' values one after another.
// Record the slot boundaries with the values. Keys retained from a project keep their original boundaries.
void set_filament_dev_options(DynamicPrintConfig &config, const std::vector<const DynamicPrintConfig *> &filament_configs,
                              const std::set<std::string> &preserve = {});

// Orca: sizes the per-slot mixed-colour metadata options to new_slot_count, keeping the first
// old_slot_count values; an option the config lacks is created.
void resize_mixed_filament_metadata(DynamicPrintConfig &config, size_t old_slot_count, size_t new_slot_count);

// Size flush_volumes_matrix to num_filaments^2 cells per nozzle, flush_volumes_vector to two values per
// filament and flush_multiplier to one per nozzle, keeping the cells the old layout had for the pairs and
// nozzles it shares with the new one; a new cell is the sum of the pair's per-filament flush volumes.
// to_delete_filament_id is the slot the old layout had and the new one lacks, or size_t(-1) for none.
// A new nozzle gets the flush multiplier 1, or the first nozzle's where lanes pick the toolheads of printer_config
// (config when null).
void resize_flush_volumes_matrix(DynamicPrintConfig &config, size_t num_filaments, size_t nozzle_nums, size_t to_delete_filament_id = size_t(-1),
                                 const ConfigBase *printer_config = nullptr);

extern void update_static_print_config_from_dynamic(ConfigBase& config, const DynamicPrintConfig& dest_config, std::vector<int> variant_index, std::set<std::string>& key_set1, int stride = 1);
extern void compute_filament_override_value(const std::string& opt_key, const ConfigOption *opt_old_machine, const ConfigOption *opt_new_machine, const ConfigOption *opt_new_filament, const DynamicPrintConfig& new_full_config,
    t_config_option_keys& diff_keys, DynamicPrintConfig& filament_overrides, std::vector<int>& f_map_indices);

void handle_legacy_sla(DynamicPrintConfig &config);

class StaticPrintConfig : public StaticConfig
{
public:
    StaticPrintConfig() {}

    // Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here.
    const ConfigDef*    def() const override { return &print_config_def; }
    // Reference to the cached list of keys.
    virtual const t_config_option_keys& keys_ref() const = 0;

protected:
    // Verify whether the opt_key has not been obsoleted or renamed.
    // Both opt_key and value may be modified by handle_legacy().
    // If the opt_key is no more valid in this version of Slic3r, opt_key is cleared by handle_legacy().
    // handle_legacy() is called internally by set_deserialize().
    void                handle_legacy(t_config_option_key &opt_key, std::string &value) const override
        { PrintConfigDef::handle_legacy(opt_key, value); }

    // Internal class for keeping a dynamic map to static options.
    class StaticCacheBase
    {
    public:
        // To be called during the StaticCache setup.
        // Add one ConfigOption into m_map_name_to_offset.
        template<typename T>
        void                opt_add(const std::string &name, const char *base_ptr, const T &opt)
        {
            assert(m_map_name_to_offset.find(name) == m_map_name_to_offset.end());
            m_map_name_to_offset[name] = (const char*)&opt - base_ptr;
        }

    protected:
        std::map<std::string, ptrdiff_t>    m_map_name_to_offset;
    };

    // Parametrized by the type of the topmost class owning the options.
    template<typename T>
    class StaticCache : public StaticCacheBase
    {
    public:
        // Calling the constructor of m_defaults with 0 forces m_defaults to not run the initialization.
        StaticCache() : m_defaults(nullptr) {}
        ~StaticCache() { delete m_defaults; m_defaults = nullptr; }

        bool                initialized() const { return ! m_keys.empty(); }

        ConfigOption*       optptr(const std::string &name, T *owner) const
        {
            const auto it = m_map_name_to_offset.find(name);
            return (it == m_map_name_to_offset.end()) ? nullptr : reinterpret_cast<ConfigOption*>((char*)owner + it->second);
        }

        const ConfigOption* optptr(const std::string &name, const T *owner) const
        {
            const auto it = m_map_name_to_offset.find(name);
            return (it == m_map_name_to_offset.end()) ? nullptr : reinterpret_cast<const ConfigOption*>((const char*)owner + it->second);
        }

        const std::vector<std::string>& keys()      const { return m_keys; }
        const T&                        defaults()  const { return *m_defaults; }

        // To be called during the StaticCache setup.
        // Collect option keys from m_map_name_to_offset,
        // assign default values to m_defaults.
        void                finalize(T *defaults, const ConfigDef *defs)
        {
            assert(defs != nullptr);
            m_defaults = defaults;
            m_keys.clear();
            m_keys.reserve(m_map_name_to_offset.size());
            for (const auto &kvp : defs->options) {
                // Find the option given the option name kvp.first by an offset from (char*)m_defaults.
                ConfigOption *opt = this->optptr(kvp.first, m_defaults);
                if (opt == nullptr)
                    // This option is not defined by the ConfigBase of type T.
                    continue;
                m_keys.emplace_back(kvp.first);
                const ConfigOptionDef *def = defs->get(kvp.first);
                assert(def != nullptr);
                if (def->default_value) {
                    if (def->default_value->type() == coEnums) {
                        // Enum list defaults are built without a keys map; set() adopts the one create_default_option() adds.
                        std::unique_ptr<ConfigOption> default_option(def->create_default_option());
                        opt->set(default_option.get());
                    } else
                        opt->set(def->default_value.get());
                }
            }
        }

    private:
        T                                  *m_defaults;
        std::vector<std::string>            m_keys;
    };
};

#define STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME) \
public: \
    /* Overrides ConfigBase::optptr(). Find ando/or create a ConfigOption instance for a given name. */ \
    const ConfigOption*      optptr(const t_config_option_key &opt_key) const override \
        { return s_cache_##CLASS_NAME.optptr(opt_key, this); } \
    /* Overrides ConfigBase::optptr(). Find ando/or create a ConfigOption instance for a given name. */ \
    ConfigOption*            optptr(const t_config_option_key &opt_key, bool create = false) override \
        { return s_cache_##CLASS_NAME.optptr(opt_key, this); } \
    /* Overrides ConfigBase::keys(). Collect names of all configuration values maintained by this configuration store. */ \
    t_config_option_keys     keys() const override { return s_cache_##CLASS_NAME.keys(); } \
    const t_config_option_keys& keys_ref() const override { return s_cache_##CLASS_NAME.keys(); } \
    static const CLASS_NAME& defaults() { assert(s_cache_##CLASS_NAME.initialized()); return s_cache_##CLASS_NAME.defaults(); } \
private: \
    friend int print_config_static_initializer(); \
    static void initialize_cache() \
    { \
        assert(! s_cache_##CLASS_NAME.initialized()); \
        if (! s_cache_##CLASS_NAME.initialized()) { \
            CLASS_NAME *inst = new CLASS_NAME(1); \
            inst->initialize(s_cache_##CLASS_NAME, (const char*)inst); \
            s_cache_##CLASS_NAME.finalize(inst, inst->def()); \
        } \
    } \
    /* Cache object holding a key/option map, a list of option keys and a copy of this static config initialized with the defaults. */ \
    static StaticPrintConfig::StaticCache<CLASS_NAME> s_cache_##CLASS_NAME;

#define STATIC_PRINT_CONFIG_CACHE(CLASS_NAME) \
    STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME) \
public: \
    /* Public default constructor will initialize the key/option cache and the default object copy if needed. */ \
    CLASS_NAME() { assert(s_cache_##CLASS_NAME.initialized()); *this = s_cache_##CLASS_NAME.defaults(); } \
protected: \
    /* Protected constructor to be called when compounded. */ \
    CLASS_NAME(int) {}

#define STATIC_PRINT_CONFIG_CACHE_DERIVED(CLASS_NAME) \
    STATIC_PRINT_CONFIG_CACHE_BASE(CLASS_NAME) \
public: \
    /* Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here. */ \
    const ConfigDef*    def() const override { return &print_config_def; } \
    /* Handle legacy and obsoleted config keys */ \
    void                handle_legacy(t_config_option_key &opt_key, std::string &value) const override \
        { PrintConfigDef::handle_legacy(opt_key, value); }

#define PRINT_CONFIG_CLASS_ELEMENT_DEFINITION(r, data, elem) BOOST_PP_TUPLE_ELEM(0, elem) BOOST_PP_TUPLE_ELEM(1, elem);
#define PRINT_CONFIG_CLASS_ELEMENT_VISIT(r, data, elem) if (! f(BOOST_PP_STRINGIZE(BOOST_PP_TUPLE_ELEM(1, elem)), this->BOOST_PP_TUPLE_ELEM(1, elem), rhs.BOOST_PP_TUPLE_ELEM(1, elem))) return;
#define PRINT_CONFIG_CLASS_ELEMENT_VISIT_SELF(r, data, elem) if (! f(BOOST_PP_STRINGIZE(BOOST_PP_TUPLE_ELEM(1, elem)), self.BOOST_PP_TUPLE_ELEM(1, elem), rhs.BOOST_PP_TUPLE_ELEM(1, elem))) return;
// Each option list is expanded into the members and again into for_each_option_pair(), which calls
// f(key, this->option, rhs.option) in declaration order and stops when f returns false. hash(),
// operator==, operator<, initialize() and apply_to() iterate the options through that visitor.
#define PRINT_CONFIG_CLASS_COMMON_BODY(CLASS_NAME) \
    size_t hash() const throw() \
    { \
        size_t seed = 0; \
        this->for_each_option_pair(*this, [&seed](const char*, const auto &a, const auto&) { boost::hash_combine(seed, a.hash()); return true; }); \
        return seed; \
    } \
    bool operator==(const CLASS_NAME &rhs) const throw() \
    { \
        bool eq = true; \
        this->for_each_option_pair(rhs, [&eq](const char*, const auto &a, const auto &b) { eq = (a == b); return eq; }); \
        return eq; \
    } \
    bool operator!=(const CLASS_NAME &rhs) const throw() { return ! (*this == rhs); } \
    bool operator<(const CLASS_NAME &rhs) const throw() \
    { \
        int c = 0; \
        this->for_each_option_pair(rhs, [&c](const char*, const auto &a, const auto &b) { if (a < b) c = -1; else if (! (a == b)) c = 1; return c == 0; }); \
        return c < 0; \
    } \
protected: \
    void initialize(StaticCacheBase &cache, const char *base_ptr) \
    { \
        this->for_each_option_pair(*this, [&cache, base_ptr](const char *key, const auto &a, const auto&) { cache.opt_add(key, base_ptr, a); return true; }); \
    }

#define PRINT_CONFIG_CLASS_DEFINE(CLASS_NAME, PARAMETER_DEFINITION_SEQ) \
class CLASS_NAME : public StaticPrintConfig { \
    STATIC_PRINT_CONFIG_CACHE(CLASS_NAME) \
public: \
    BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_DEFINITION, _, PARAMETER_DEFINITION_SEQ) \
    template<typename F> void for_each_option_pair(const CLASS_NAME &rhs, F &&f) const { visit_option_pairs(*this, rhs, f); } \
    /* Defined in PrintConfig.cpp. */ \
    bool apply_to(ConfigBase &target) const override; \
    PRINT_CONFIG_CLASS_COMMON_BODY(CLASS_NAME) \
private: \
    /* The one expansion of the option list, for a const self and for apply_to()'s mutable target. */ \
    template<typename Self, typename F> static void visit_option_pairs(Self &self, const CLASS_NAME &rhs, F &&f) \
    { \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_VISIT_SELF, _, PARAMETER_DEFINITION_SEQ) \
    } \
};

#define PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM(r, data, i, elem) BOOST_PP_COMMA_IF(i) public elem
#define PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST(CLASSES_PARENTS_TUPLE) BOOST_PP_SEQ_FOR_EACH_I(PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM(r, VALUE, i, elem) BOOST_PP_COMMA_IF(i) elem(VALUE)
#define PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, VALUE) BOOST_PP_SEQ_FOR_EACH_I(PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM, VALUE, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM(r, data, elem) this->elem::initialize(cache, base_ptr);
#define PRINT_CONFIG_CLASS_DERIVED_INITCACHE(CLASSES_PARENTS_TUPLE) BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE))
#define PRINT_CONFIG_CLASS_DERIVED_HASH(r, data, elem) boost::hash_combine(seed, static_cast<const elem*>(this)->hash());
#define PRINT_CONFIG_CLASS_DERIVED_EQUAL(r, data, elem) \
    if (! (*static_cast<const elem*>(this) == static_cast<const elem&>(rhs))) return false;

// Generic version, with or without new parameters. Don't use this directly.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE1(CLASS_NAME, CLASSES_PARENTS_TUPLE, PARAMETER_DEFINITION, PARAMETER_VISIT) \
class CLASS_NAME : PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST(CLASSES_PARENTS_TUPLE) { \
    STATIC_PRINT_CONFIG_CACHE_DERIVED(CLASS_NAME) \
    CLASS_NAME() : PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, 0) { assert(s_cache_##CLASS_NAME.initialized()); *this = s_cache_##CLASS_NAME.defaults(); } \
public: \
    PARAMETER_DEFINITION \
    template<typename F> void for_each_option_pair(const CLASS_NAME &rhs, F &&f) const { PARAMETER_VISIT } \
    /* Its parents each apply themselves to a target member by member, so this one keeps the lookup by name. */ \
    bool apply_to(ConfigBase &/*target*/) const override { return false; } \
    size_t hash() const throw() \
    { \
        size_t seed = 0; \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_HASH, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE)) \
        this->for_each_option_pair(*this, [&seed](const char*, const auto &a, const auto&) { boost::hash_combine(seed, a.hash()); return true; }); \
        return seed; \
    } \
    bool operator==(const CLASS_NAME &rhs) const throw() \
    { \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_DERIVED_EQUAL, _, BOOST_PP_TUPLE_TO_SEQ(CLASSES_PARENTS_TUPLE)) \
        bool eq = true; \
        this->for_each_option_pair(rhs, [&eq](const char*, const auto &a, const auto &b) { eq = (a == b); return eq; }); \
        return eq; \
    } \
    bool operator!=(const CLASS_NAME &rhs) const throw() { return ! (*this == rhs); } \
protected: \
    CLASS_NAME(int) : PRINT_CONFIG_CLASS_DERIVED_INITIALIZER(CLASSES_PARENTS_TUPLE, 1) {} \
    void initialize(StaticCacheBase &cache, const char* base_ptr) { \
        PRINT_CONFIG_CLASS_DERIVED_INITCACHE(CLASSES_PARENTS_TUPLE) \
        this->for_each_option_pair(*this, [&cache, base_ptr](const char *key, const auto &a, const auto&) { cache.opt_add(key, base_ptr, a); return true; }); \
    } \
};
// Variant without adding new parameters.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE0(CLASS_NAME, CLASSES_PARENTS_TUPLE) \
    PRINT_CONFIG_CLASS_DERIVED_DEFINE1(CLASS_NAME, CLASSES_PARENTS_TUPLE, BOOST_PP_EMPTY(), BOOST_PP_EMPTY())
// Variant with adding new parameters.
#define PRINT_CONFIG_CLASS_DERIVED_DEFINE(CLASS_NAME, CLASSES_PARENTS_TUPLE, PARAMETER_DEFINITION_SEQ) \
    PRINT_CONFIG_CLASS_DERIVED_DEFINE1(CLASS_NAME, CLASSES_PARENTS_TUPLE, \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_DEFINITION, _, PARAMETER_DEFINITION_SEQ), \
        BOOST_PP_SEQ_FOR_EACH(PRINT_CONFIG_CLASS_ELEMENT_VISIT, _, PARAMETER_DEFINITION_SEQ))

// This object is mapped to Perl as Slic3r::Config::PrintObject.
PRINT_CONFIG_CLASS_DEFINE(
    PrintObjectConfig,

    ((ConfigOptionFloat,               brim_object_gap))
    ((ConfigOptionFloat,               brim_flow_ratio))
    ((ConfigOptionInt,                 brim_filament_id))
    ((ConfigOptionBool,                brim_use_efc_outline))
    ((ConfigOptionEnum<BrimType>,      brim_type))
    ((ConfigOptionFloat,               brim_width))
    ((ConfigOptionFloat,               leading_brim_length))
    ((ConfigOptionFloat,               extra_brim_width))
    ((ConfigOptionFloat,               brim_ears_detection_length))
    ((ConfigOptionFloat,               brim_ears_max_angle))
    ((ConfigOptionBool,                brim_ears_outer_only))
    ((ConfigOptionFloat,               skirt_start_angle))
    ((ConfigOptionBool,                bridge_no_support))
    ((ConfigOptionFloat,               elefant_foot_compensation))
    ((ConfigOptionInt,                 elefant_foot_compensation_layers))
    ((ConfigOptionPercent,             elefant_foot_layers_density))
    ((ConfigOptionFloat,               max_bridge_length))
    ((ConfigOptionFloatOrPercent,      line_width))
    // Force the generation of solid shells between adjacent materials/volumes.
    ((ConfigOptionBool,                interface_shells))
    ((ConfigOptionFloat,               layer_height))
    ((ConfigOptionFloat,               mmu_segmented_region_max_width))
    ((ConfigOptionFloat,               mmu_segmented_region_interlocking_depth))
    ((ConfigOptionFloat,               raft_contact_distance))
    ((ConfigOptionFloat,               raft_expansion))
    ((ConfigOptionPercent,             raft_first_layer_density))
    ((ConfigOptionFloat,               raft_first_layer_expansion))
    ((ConfigOptionInt,                 raft_layers))
    ((ConfigOptionEnum<SeamPosition>,  seam_position))
    ((ConfigOptionBool,                staggered_inner_seams))
    ((ConfigOptionFloat,               slice_closing_radius))
    ((ConfigOptionEnum<SlicingMode>,   slicing_mode))
    ((ConfigOptionBool,                enable_support))
    // Automatic supports (generated based on support_threshold_angle).
    ((ConfigOptionEnum<SupportType>,   support_type))
    // Direction of the support pattern (in XY plane).`
    ((ConfigOptionFloat,               support_angle))
    ((ConfigOptionBool,                support_on_build_plate_only))
    ((ConfigOptionBool,                support_critical_regions_only))
    ((ConfigOptionBool,                support_remove_small_overhang))
    ((ConfigOptionFloat,               support_top_z_distance))
    ((ConfigOptionFloat,               support_bottom_z_distance))
    ((ConfigOptionInt,                 enforce_support_layers))
    ((ConfigOptionInt,                 support_filament))
    ((ConfigOptionFloatOrPercent,      support_line_width))
    ((ConfigOptionBool,                support_interface_not_for_body))
    ((ConfigOptionBool,                support_interface_loop_pattern))
    ((ConfigOptionInt,                 support_interface_filament))
    ((ConfigOptionInt,                 support_interface_top_layers))
    ((ConfigOptionInt,                 support_interface_bottom_layers))
    // Spacing between interface lines (the hatching distance). Set zero to get a solid interface.
    ((ConfigOptionFloat,               support_interface_spacing))
    ((ConfigOptionFloatsNullable,      support_interface_speed))
    ((ConfigOptionFloatsOrPercentsNullable, support_interface_volumetric_flow))
    ((ConfigOptionEnum<SupportMaterialPattern>, support_base_pattern))
    ((ConfigOptionEnum<SupportMaterialInterfacePattern>, support_interface_pattern))
    // Spacing between support material lines (the hatching distance).
    ((ConfigOptionFloat,               support_base_pattern_spacing))
    ((ConfigOptionFloat,               support_expansion))
    ((ConfigOptionFloatsNullable,      support_speed))
    ((ConfigOptionFloatsOrPercentsNullable, support_volumetric_flow))
    // Object options, like the support speeds they change: supports print with their object's config, not a region's.
    ((ConfigOptionFloatsOrPercentsNullable, small_support_perimeter_speed))
    ((ConfigOptionFloatsNullable,      small_support_perimeter_threshold))
    ((ConfigOptionEnum<SupportMaterialStyle>, support_style))

    // Orca: a flag enabling the ability to override flow ratios
    ((ConfigOptionBool,     set_other_flow_ratios))
    // Orca: support-related flow ratios (available for overriding, if set_other_flow_ratios is enabled)
    ((ConfigOptionFloat,    support_flow_ratio))
    ((ConfigOptionFloat,    support_interface_flow_ratio))

    // BBS
    //((ConfigOptionBool,                independent_support_layer_height))
    // Orca internal thick bridge
    ((ConfigOptionBool,                thick_bridges))
    ((ConfigOptionBool,                thick_internal_bridges))
    ((ConfigOptionEnum<InternalBridgeFilter>,  dont_filter_internal_bridges))
    // Orca
    ((ConfigOptionEnum<EnableExtraBridgeLayer>,  enable_extra_bridge_layer))
    ((ConfigOptionPercent,              internal_bridge_density))
    // Overhang angle threshold.
    ((ConfigOptionInt,                 support_threshold_angle))
    ((ConfigOptionFloatOrPercent,      support_threshold_overlap))
    ((ConfigOptionFloat,               support_object_xy_distance))
    ((ConfigOptionFloat,               support_object_first_layer_gap))
    ((ConfigOptionBool,                support_ironing))
    ((ConfigOptionEnum<InfillPattern>, support_ironing_pattern))
    ((ConfigOptionPercent,             support_ironing_flow))
    ((ConfigOptionFloat,               support_ironing_spacing))
    ((ConfigOptionFloat,               xy_hole_compensation))
    ((ConfigOptionFloat,               xy_contour_compensation))
    ((ConfigOptionBool,                flush_into_objects))
    // BBS
    ((ConfigOptionBool,                flush_into_infill))
    ((ConfigOptionBool,                flush_into_support))
    // Marker for the auto-generated belt purge prism; identifies the object to
    // the auto-manager (GUI) and the layer-grid alignment step (backend).
    ((ConfigOptionBool,                belt_purge_tower_object))
    // BBS
    ((ConfigOptionFloat,              tree_support_branch_distance))
    ((ConfigOptionFloat,              tree_support_tip_diameter))
    ((ConfigOptionFloat,              tree_support_branch_diameter))
    ((ConfigOptionFloat,              tree_support_branch_angle))
    ((ConfigOptionFloat,              tree_support_branch_diameter_angle))
    ((ConfigOptionFloat,              tree_support_angle_slow))
    ((ConfigOptionInt,                tree_support_wall_count))
    ((ConfigOptionBool,               tree_support_auto_brim))
    ((ConfigOptionFloat,              tree_support_brim_width))
    ((ConfigOptionBool,               detect_narrow_internal_solid_infill))
    // ((ConfigOptionBool,               adaptive_layer_height))
    ((ConfigOptionFloat,              support_bottom_interface_spacing))
    ((ConfigOptionEnum<PerimeterGeneratorType>, wall_generator))
    ((ConfigOptionPercent,            wall_transition_length))
    ((ConfigOptionPercent,            wall_transition_filter_deviation))
    ((ConfigOptionFloat,              wall_transition_angle))
    ((ConfigOptionInt,                wall_distribution_count))
    ((ConfigOptionPercent,            min_feature_size))
    ((ConfigOptionPercent,            initial_layer_min_bead_width))
    ((ConfigOptionPercent,            min_bead_width))

    // Orca
    ((ConfigOptionFloat,              wall_maximum_resolution))
    ((ConfigOptionFloat,              wall_maximum_deviation))
    ((ConfigOptionFloat,              make_overhang_printable_angle))
    ((ConfigOptionFloat,              make_overhang_printable_hole_size))
    ((ConfigOptionFloat,              tree_support_branch_distance_organic))
    ((ConfigOptionPercent,            tree_support_top_rate))
    ((ConfigOptionFloat,              tree_support_branch_diameter_organic))
    ((ConfigOptionFloat,              tree_support_branch_angle_organic))
    ((ConfigOptionEnum<GapFillTarget>,gap_fill_target))
    ((ConfigOptionFloat,              min_length_factor))

    // Move all acceleration and jerk settings to object
    ((ConfigOptionFloatsNullable,           default_acceleration))
    ((ConfigOptionFloatsNullable,           outer_wall_acceleration))
    ((ConfigOptionFloatsNullable,           inner_wall_acceleration))
    ((ConfigOptionFloatsNullable,           top_surface_acceleration))
    ((ConfigOptionFloatsNullable,           initial_layer_acceleration))
    ((ConfigOptionFloatsOrPercentsNullable, bridge_acceleration))
    ((ConfigOptionFloatsNullable,           travel_acceleration))
    ((ConfigOptionFloatsOrPercentsNullable, sparse_infill_acceleration))
    ((ConfigOptionFloatsOrPercentsNullable, internal_solid_infill_acceleration))

    ((ConfigOptionFloatsNullable,     default_jerk))
    ((ConfigOptionFloatsNullable,     outer_wall_jerk))
    ((ConfigOptionFloatsNullable,     inner_wall_jerk))
    ((ConfigOptionFloatsNullable,     infill_jerk))
    ((ConfigOptionFloatsNullable,     top_surface_jerk))
    ((ConfigOptionFloatsNullable,     initial_layer_jerk))
    ((ConfigOptionFloatsNullable,     travel_jerk))
    ((ConfigOptionBool,               precise_z_height))
    ((ConfigOptionFloatsNullable,     default_junction_deviation))

    ((ConfigOptionBool, interlocking_beam))
    ((ConfigOptionFloat,interlocking_beam_width))
    ((ConfigOptionFloat,interlocking_orientation))
    ((ConfigOptionInt,  interlocking_beam_layer_count))
    ((ConfigOptionInt,  interlocking_depth))
    ((ConfigOptionInt,  interlocking_boundary_avoidance))

    // Orca: internal use only
    ((ConfigOptionBool,  calib_flowrate_topinfill_special_order)) // ORCA: special flag for flow rate calibration

    // IDEX/IQEX parallel print mode (per-print selection, stores mode name or "primary")
    ((ConfigOptionString,              imex_parallel_mode))
    // Per-plate head→filament override for MMU-equipped printers.
    // Serialized as compact "phys:slot,phys:slot" (1-based filament slots, matches UI).
    // Empty string means "use first_filament_for_physical_head defaults everywhere".
    ((ConfigOptionString,              imex_head_filament_map))
)

// This object is mapped to Perl as Slic3r::Config::PrintRegion.
PRINT_CONFIG_CLASS_DEFINE(
    PrintRegionConfig,

    ((ConfigOptionInts,  print_extruder_id))
    ((ConfigOptionStrings,  print_extruder_variant))
    ((ConfigOptionFloatsNullable,       range_extruder_layer_height))
    ((ConfigOptionBool,                 range_height_all_extruders))
    ((ConfigOptionFloat,                range_base_layer_height))
    ((ConfigOptionInt,                  bottom_shell_layers))
    ((ConfigOptionFloat,                bottom_shell_thickness))
    ((ConfigOptionInt,                  bottom_color_penetration_layers))
    ((ConfigOptionBool,                 range_spiral_mode))
    ((ConfigOptionBool,                 range_spiral_mode_smooth))
    ((ConfigOptionFloatOrPercent,       range_spiral_max_xy_smoothing))
    ((ConfigOptionFloat,                range_spiral_starting_flow_ratio))
    ((ConfigOptionFloat,                range_spiral_finishing_flow_ratio))
    ((ConfigOptionFloat,                bridge_angle))
    ((ConfigOptionFloat,                internal_bridge_angle)) // ORCA: Internal bridge angle override
    ((ConfigOptionBool,                 relative_bridge_angle)) // ORCA: Relative bridge angle flag
    ((ConfigOptionFloat,                bridge_flow))
    ((ConfigOptionFloatOrPercent,       bridge_line_width))
    ((ConfigOptionFloat,                internal_bridge_flow))
    ((ConfigOptionFloatsNullable,       bridge_speed))
    ((ConfigOptionFloatsOrPercentsNullable, internal_bridge_speed))
    ((ConfigOptionFloatsOrPercentsNullable, wave_bridge_speed))
    ((ConfigOptionFloatsOrPercentsNullable, bridge_volumetric_flow))
    ((ConfigOptionFloatsOrPercentsNullable, internal_bridge_volumetric_flow))
    ((ConfigOptionEnum<EnsureVerticalShellThickness>,   ensure_vertical_shell_thickness))
    ((ConfigOptionPercent,              top_surface_density))
    ((ConfigOptionPercent,               bottom_surface_density))
    ((ConfigOptionEnum<InfillPattern>,  top_surface_pattern))
    ((ConfigOptionEnum<InfillPattern>,  bottom_surface_pattern))
    ((ConfigOptionEnum<SurfaceFillOrder>, top_surface_fill_order))
    ((ConfigOptionEnum<SurfaceFillOrder>, bottom_surface_fill_order))
    ((ConfigOptionBool,                 top_surface_global_fill))
    ((ConfigOptionBool,                 bottom_surface_global_fill))
    ((ConfigOptionEnum<InfillPattern>,  bridge_pattern))
    ((ConfigOptionEnum<InfillPattern>,  cantilever_bridge_pattern))
    ((ConfigOptionEnum<SurfaceFillOrder>, bridge_fill_order))
    ((ConfigOptionBool,                 bridge_global_fill))
    ((ConfigOptionBool,                 thick_wave_bridges))
    ((ConfigOptionEnum<InfillPattern>, internal_solid_infill_pattern))
    ((ConfigOptionFloatOrPercent,       outer_wall_line_width))
    ((ConfigOptionFloatsNullable,       outer_wall_speed))
    ((ConfigOptionFloatsOrPercentsNullable, outer_wall_volumetric_flow))
    ((ConfigOptionFloat,                infill_direction))
    ((ConfigOptionFloat,                solid_infill_direction))
    ((ConfigOptionFloat,                top_layer_direction))
    ((ConfigOptionFloat,                bottom_layer_direction))
    ((ConfigOptionString,               solid_infill_rotate_template))
    ((ConfigOptionBool,                 symmetric_infill_y_axis))
    ((ConfigOptionBool,                 infill_complete_top))
    ((ConfigOptionFloat,                infill_shift_step))
    ((ConfigOptionString,               sparse_infill_rotate_template))
    ((ConfigOptionPercent,              sparse_infill_density))
    ((ConfigOptionEnum<InfillPattern>,  sparse_infill_pattern))
    ((ConfigOptionPercent,              sparse_infill_smooth_factor))
    ((ConfigOptionFloat,                lateral_lattice_angle_1))
    ((ConfigOptionFloat,                lateral_lattice_angle_2))
    ((ConfigOptionFloat,                infill_overhang_angle))
    ((ConfigOptionFloat,                lightning_overhang_angle))
    ((ConfigOptionFloat,                lightning_prune_angle))
    ((ConfigOptionFloat,                lightning_straightening_angle))
    ((ConfigOptionBool,                 align_infill_direction_to_model))
    ((ConfigOptionEnum<CenterOfSurfacePattern>, center_of_surface_pattern))
    ((ConfigOptionBool,                 separated_infills))
    ((ConfigOptionString,               extra_solid_infills))
    ((ConfigOptionEnum<FuzzySkinType>,  fuzzy_skin))
    ((ConfigOptionFloat,                fuzzy_skin_thickness))
    ((ConfigOptionFloat,                fuzzy_skin_point_distance))
    ((ConfigOptionBool,                 fuzzy_skin_first_layer))
    ((ConfigOptionEnum<NoiseType>,      fuzzy_skin_noise_type))
    ((ConfigOptionEnum<FuzzySkinMode>,  fuzzy_skin_mode))
    ((ConfigOptionFloat,                fuzzy_skin_scale))
    ((ConfigOptionInt,                  fuzzy_skin_octaves))
    ((ConfigOptionFloat,                fuzzy_skin_persistence))
    ((ConfigOptionInt,                  fuzzy_skin_ripples_per_layer))
    ((ConfigOptionPercent,              fuzzy_skin_ripple_offset))
    ((ConfigOptionInt,                  fuzzy_skin_layers_between_ripple_offset))
    ((ConfigOptionFloatsNullable,       gap_infill_speed))
    ((ConfigOptionFloatsOrPercentsNullable, gap_infill_volumetric_flow))
    ((ConfigOptionInt,                  sparse_infill_filament_id))
    ((ConfigOptionFloatOrPercent,       sparse_infill_line_width))
    ((ConfigOptionPercent,              infill_wall_overlap))
    ((ConfigOptionPercent,              top_bottom_infill_wall_overlap))
    ((ConfigOptionFloatsNullable,       sparse_infill_speed))
    ((ConfigOptionFloatsOrPercentsNullable, sparse_infill_volumetric_flow))
    ((ConfigOptionPercent, skeleton_infill_density))
    ((ConfigOptionPercent, skin_infill_density))
    ((ConfigOptionFloat, infill_lock_depth))
    ((ConfigOptionFloat, skin_infill_depth))
    ((ConfigOptionFloatOrPercent, skin_infill_line_width))
    ((ConfigOptionFloatOrPercent, skeleton_infill_line_width))
    ((ConfigOptionBool, infill_combination))
    // Orca:
    ((ConfigOptionFloatOrPercent,                infill_combination_max_layer_height))
    ((ConfigOptionInt,                  fill_multiline))
    ((ConfigOptionEnum<InfillStrategy>, sparse_infill_strategy))
    ((ConfigOptionEnum<AdaptiveInfillMode>, adaptive_infill_mode))
    ((ConfigOptionPercent,              adaptive_infill_interior_density))
    ((ConfigOptionEnum<AdaptiveInfillGradient>, adaptive_infill_gradient))
    ((ConfigOptionBool,                 gyroid_optimized))
    // Ironing options
    ((ConfigOptionEnum<IroningType>, ironing_type))
    ((ConfigOptionEnum<InfillPattern>, ironing_pattern))
    ((ConfigOptionPercent, ironing_flow))
    ((ConfigOptionFloat, ironing_spacing))
    ((ConfigOptionFloat, ironing_inset))
    ((ConfigOptionFloat, ironing_direction))
    ((ConfigOptionFloat, ironing_speed))
    ((ConfigOptionFloat, ironing_angle))
    ((ConfigOptionBool, ironing_angle_fixed))
    // Filament Ironing
    ((ConfigOptionPercentsNullable, filament_ironing_flow))
    ((ConfigOptionFloatsNullable, filament_ironing_spacing))
    ((ConfigOptionFloatsNullable, filament_ironing_inset))
    ((ConfigOptionFloatsNullable, filament_ironing_speed))
    // Detect bridging perimeters
    ((ConfigOptionBool, detect_overhang_wall))
    ((ConfigOptionBool, unsupported_wall_last))
    ((ConfigOptionInt, outer_wall_filament_id))
    ((ConfigOptionInt, inner_wall_filament_id))
    ((ConfigOptionFloatOrPercent, inner_wall_line_width))
    ((ConfigOptionFloatsNullable, inner_wall_speed))
    ((ConfigOptionFloatsOrPercentsNullable, inner_wall_volumetric_flow))
    // Total number of perimeters.
    ((ConfigOptionInt, wall_loops))
    ((ConfigOptionBool, alternate_extra_wall))
    ((ConfigOptionFloat, minimum_sparse_infill_area))
    ((ConfigOptionInt, internal_solid_filament_id))
    ((ConfigOptionInt, top_surface_filament_id))
    ((ConfigOptionInt, bottom_surface_filament_id))
    ((ConfigOptionFloatOrPercent, internal_solid_infill_line_width))
    ((ConfigOptionFloatsNullable, internal_solid_infill_speed))
    ((ConfigOptionFloatsOrPercentsNullable, internal_solid_infill_volumetric_flow))
    // Detect thin walls.
    ((ConfigOptionBool, detect_thin_wall))
    ((ConfigOptionFloatOrPercent, top_surface_line_width))
    ((ConfigOptionInt, top_shell_layers))
    ((ConfigOptionFloat, top_shell_thickness))
    ((ConfigOptionInt, top_color_penetration_layers))
    ((ConfigOptionFloat, top_surface_expansion))
    ((ConfigOptionFloat, top_surface_expansion_margin))
    ((ConfigOptionEnum<TopSurfaceExpansionDirection>, top_surface_expansion_direction))
    ((ConfigOptionFloat, bottom_surface_expansion))
    ((ConfigOptionFloat, bottom_surface_expansion_margin))
    ((ConfigOptionEnum<TopSurfaceExpansionDirection>, bottom_surface_expansion_direction))
    ((ConfigOptionFloatsNullable, top_surface_speed))
    ((ConfigOptionFloatsOrPercentsNullable, top_surface_volumetric_flow))
    //BBS
    ((ConfigOptionBoolsNullable,            enable_overhang_speed))
    ((ConfigOptionBoolsNullable,            allow_overhang_speedup))
    ((ConfigOptionFloatsOrPercentsNullable, overhang_0_4_speed))
    ((ConfigOptionFloatsOrPercentsNullable, overhang_1_4_speed))
    ((ConfigOptionFloatsOrPercentsNullable, overhang_2_4_speed))
    ((ConfigOptionFloatsOrPercentsNullable, overhang_3_4_speed))
    ((ConfigOptionFloatsOrPercentsNullable, overhang_4_4_speed))
    ((ConfigOptionBool,                 only_one_wall_top))

    //SoftFever
    ((ConfigOptionFloatOrPercent,       min_width_top_surface))
    ((ConfigOptionBool,                 only_one_wall_first_layer))
    ((ConfigOptionBool,                 only_one_wall_bottom))
    ((ConfigOptionFloat,                print_flow_ratio))
    ((ConfigOptionFloatOrPercent,       seam_gap))
    ((ConfigOptionBool,                 role_based_wipe_speed))
    ((ConfigOptionFloatOrPercent,       wipe_speed))
    ((ConfigOptionBool,                 wipe_on_loops))
    ((ConfigOptionBool,                 wipe_inward))
    ((ConfigOptionFloatOrPercent,        wipe_inward_distance))
    ((ConfigOptionBool,                 wipe_before_external_loop))
    ((ConfigOptionBool,                 retract_after_outer_wall))
    ((ConfigOptionEnum<WallInfillOrder>, wall_infill_order))
    ((ConfigOptionBool,                 precise_outer_wall))
    ((ConfigOptionPercent,              bridge_density))
    ((ConfigOptionFloat,                 filter_out_gap_fill))
    ((ConfigOptionFloatsOrPercentsNullable, small_perimeter_speed))
    ((ConfigOptionFloatsNullable,           small_perimeter_threshold))
    ((ConfigOptionFloatsNullable,       top_solid_infill_flow_ratio))
    ((ConfigOptionFloat,                bottom_solid_infill_flow_ratio))
    ((ConfigOptionFloatOrPercent,       infill_anchor))
    ((ConfigOptionFloatOrPercent,       infill_anchor_max))

    // Orca
    ((ConfigOptionBool,                 make_overhang_printable))
    ((ConfigOptionBool,                 extra_perimeters_on_overhangs))
    ((ConfigOptionBoolsNullable,        slowdown_for_curled_perimeters))
    ((ConfigOptionBool,                 hole_to_polyhole))
    ((ConfigOptionFloatOrPercent,       hole_to_polyhole_threshold))
    ((ConfigOptionBool,                 hole_to_polyhole_twisted))
    ((ConfigOptionInt,                  hole_to_polyhole_max_edges))

    ((ConfigOptionBool,                 overhang_reverse))
    ((ConfigOptionBool,                 overhang_reverse_internal_only))
    ((ConfigOptionFloatOrPercent,       overhang_reverse_threshold))
    ((ConfigOptionEnum<CounterboreHoleBridgingOption>, counterbore_hole_bridging))
    ((ConfigOptionEnum<WallSequence>,  wall_sequence))
    ((ConfigOptionBool,                is_infill_first))
    ((ConfigOptionBool,                first_layer_infill_first))
    ((ConfigOptionBool,                small_area_infill_flow_compensation))
    ((ConfigOptionEnum<WallDirection>,  wall_direction))

    // Orca: other flow ratios (available for overriding, if set_other_flow_ratios is enabled)
    ((ConfigOptionFloat,                first_layer_flow_ratio))
    ((ConfigOptionFloat,                outer_wall_flow_ratio))
    ((ConfigOptionFloat,                inner_wall_flow_ratio))
    ((ConfigOptionFloat,                overhang_flow_ratio))
    ((ConfigOptionFloat,                sparse_infill_flow_ratio))
    ((ConfigOptionFloat,                internal_solid_infill_flow_ratio))
    ((ConfigOptionFloat,                gap_fill_flow_ratio))

    // Orca: seam slopes
    ((ConfigOptionEnum<SeamScarfType>,  seam_slope_type))
    ((ConfigOptionBool,                 seam_slope_conditional))
    ((ConfigOptionInt,                  scarf_angle_threshold))
    ((ConfigOptionFloatOrPercent,       seam_slope_start_height))
    ((ConfigOptionBool,                 seam_slope_entire_loop))
    ((ConfigOptionFloat,                seam_slope_min_length))
    ((ConfigOptionInt,                  seam_slope_steps))
    ((ConfigOptionBool,                 seam_slope_inner_walls))
    ((ConfigOptionFloatOrPercent,       scarf_joint_speed))
    ((ConfigOptionFloat,                scarf_joint_flow_ratio))
    ((ConfigOptionPercent,              scarf_overhang_threshold))
    
    // Orca: Z Anti-Aliasing (aka Z Contouring)
    ((ConfigOptionBool, zaa_enabled))
    ((ConfigOptionBool, zaa_dont_alternate_fill_direction))
    ((ConfigOptionFloat, zaa_min_z))
    ((ConfigOptionFloat, zaa_minimize_perimeter_height))
    )

PRINT_CONFIG_CLASS_DEFINE(
    MachineEnvelopeConfig,

    // Orca: whether emit machine limits into the beginning of the G-code.
    ((ConfigOptionBool,                 emit_machine_limits_to_gcode))
    // M201 X... Y... Z... E... [mm/sec^2]
    ((ConfigOptionFloats,               machine_max_acceleration_x))
    ((ConfigOptionFloats,               machine_max_acceleration_y))
    ((ConfigOptionFloats,               machine_max_acceleration_z))
    ((ConfigOptionFloats,               machine_max_acceleration_e))
    // M203 X... Y... Z... E... [mm/sec]
    ((ConfigOptionFloats,               machine_max_speed_x))
    ((ConfigOptionFloats,               machine_max_speed_y))
    ((ConfigOptionFloats,               machine_max_speed_z))
    ((ConfigOptionFloats,               machine_max_speed_e))

    // M204 P... R... T...[mm/sec^2]
    ((ConfigOptionFloats,               machine_max_acceleration_extruding))
    ((ConfigOptionFloats,               machine_max_acceleration_retracting))
    ((ConfigOptionFloats,               machine_max_acceleration_travel))

    // M205 X... Y... Z... E... [mm/sec]
    ((ConfigOptionFloats,               machine_max_jerk_x))
    ((ConfigOptionFloats,               machine_max_jerk_y))
    ((ConfigOptionFloats,               machine_max_jerk_z))
    ((ConfigOptionFloats,               machine_max_jerk_e))
    // M205 J... [mm]
    ((ConfigOptionFloats,               machine_max_junction_deviation))
    // M205 T... [mm/sec]
    ((ConfigOptionFloats,               machine_min_travel_rate))
    // M205 S... [mm/sec]
    ((ConfigOptionFloats,               machine_min_extruding_rate))
    // Bedslinger mass/force model: drive the per-layer Y-axis
    // acceleration limit (curr_y_acceleration_limit) and the printed-mass check.
    // Default 0 => inactive for every existing printer (mass model reads them as disabled).
    ((ConfigOptionFloat,                machine_max_force_Y))
    ((ConfigOptionFloat,                machine_bed_mass_Y))
    ((ConfigOptionFloat,                machine_max_printed_mass))

    //resonance avoidance ported from qidi slicer
    ((ConfigOptionBool,                 resonance_avoidance))
    ((ConfigOptionFloat,                min_resonance_avoidance_speed))
    ((ConfigOptionFloat,                max_resonance_avoidance_speed))

    //Orca: Input shaping
    ((ConfigOptionBool,                 input_shaping_emit))
    ((ConfigOptionEnum<InputShaperType>, input_shaping_type))
    ((ConfigOptionFloat,                input_shaping_freq_x))
    ((ConfigOptionFloat,                input_shaping_freq_y))
    ((ConfigOptionFloat,                input_shaping_damp_x))
    ((ConfigOptionFloat,                input_shaping_damp_y))
)

// This object is mapped to Perl as Slic3r::Config::GCode.
PRINT_CONFIG_CLASS_DEFINE(
    GCodeConfig,

    ((ConfigOptionString,              before_layer_change_gcode))
    ((ConfigOptionString,              printing_by_object_gcode))
    ((ConfigOptionFloats,              deretraction_speed))
    //BBS
    ((ConfigOptionEnum<ArcFittingMode>, enable_arc_fitting))
    ((ConfigOptionString,              machine_end_gcode))
    ((ConfigOptionStrings,             filament_end_gcode))
    ((ConfigOptionFloatsNullable,      filament_flow_ratio))
    ((ConfigOptionBools,               enable_pressure_advance))
    ((ConfigOptionFloats,              pressure_advance))
    // Orca: adaptive pressure advance and calibration model
    ((ConfigOptionBools,                adaptive_pressure_advance))
    ((ConfigOptionBools,                adaptive_pressure_advance_overhangs))
    ((ConfigOptionStrings,             adaptive_pressure_advance_model))
    ((ConfigOptionFloats,              adaptive_pressure_advance_bridges))
    //
    ((ConfigOptionFloat,               fan_kickstart))
    ((ConfigOptionBool,                fan_speedup_overhangs))
    ((ConfigOptionFloat,               fan_speedup_time))
    // ORCA: minimum PWM (as a percent 0-100) emitted when the part-cooling fan is asked for a non-zero speed.
    // Used to overcome the PWM start-up threshold on fans that cannot spool below a certain duty cycle.
    // A value of 0 (the default) leaves behaviour unchanged. A fan command of 0 (off) is always honoured.
    ((ConfigOptionInt,                 part_cooling_fan_min_pwm))
    ((ConfigOptionFloats,              filament_diameter))
    ((ConfigOptionBoolsNullable,       filament_adaptive_volumetric_speed))
    ((ConfigOptionStrings,             volumetric_speed_coefficients))
    ((ConfigOptionInts,              filament_adhesiveness_category))
    ((ConfigOptionFloats,              filament_density))
    ((ConfigOptionStrings,             filament_type))
    ((ConfigOptionBools,               filament_soluble))
    ((ConfigOptionStrings,             filament_ids))
    ((ConfigOptionStrings,             filament_colour))
    ((ConfigOptionStrings,             filament_vendor))
    ((ConfigOptionBools,               filament_is_support))
    // Mixed-color filament: a virtual slot realized from 2-3 physical filaments.
    ((ConfigOptionBools,               filament_is_mixed))
    ((ConfigOptionStrings,             filament_mixed_components))
    ((ConfigOptionStrings,             filament_mixed_sublayer_ratios))
    ((ConfigOptionBools,               filament_mixed_gradient))
    ((ConfigOptionStrings,             filament_mixed_gradient_range))
    ((ConfigOptionStrings,             filament_mixed_gradient_curve))
    ((ConfigOptionBools,               filament_mixed_gradient_per_part))
    ((ConfigOptionInts,                filament_printable))
    ((ConfigOptionInts,                filament_extruder_compatibility))
    ((ConfigOptionFloats,              filament_change_length))
    ((ConfigOptionFloats,              filament_cost))
    ((ConfigOptionStrings,             default_filament_colour))
    ((ConfigOptionInts,                temperature_vitrification))  //BBS
    ((ConfigOptionInts,                fins_extrude_safe_temp))  // per-filament safe temp for hotend fin extrusion (H3C), exposed to G-code
    ((ConfigOptionFloats,              filament_max_volumetric_speed))
    ((ConfigOptionFloats,              filament_max_external_volumetric_speed))
    ((ConfigOptionInts,                required_nozzle_HRC))
    ((ConfigOptionEnum<FilamentMapMode>, filament_map_mode))
    ((ConfigOptionInts,                filament_map))
    ((ConfigOptionInts,                filament_volume_map))
    ((ConfigOptionStrings,             filament_diameter_map))
    ((ConfigOptionBool,                multi_nozzle_diameter_mode))
    ((ConfigOptionInts,                filament_nozzle_map))
    // Multi nozzle diameter mode (H3C): per-filament chosen nozzle diameter ("" = not chosen).
    ((ConfigOptionStrings,             filament_diameter_map))
    ((ConfigOptionInts,                filament_map_2)) //used for multi nozzle, map filament to the index identified by extruder+nozzle_volume_type
    //((ConfigOptionInts,                filament_extruder_id))
    ((ConfigOptionStrings,             filament_extruder_variant))
    ((ConfigOptionInts,                filament_self_index))
    ((ConfigOptionBool,                support_object_skip_flush))
    ((ConfigOptionEnum<BedTempFormula>, bed_temperature_formula))
    ((ConfigOptionInts,                physical_extruder_map))
    ((ConfigOptionIntsNullable,        nozzle_flush_dataset))
    ((ConfigOptionFloatsNullable,      filament_flush_volumetric_speed))
    ((ConfigOptionIntsNullable,        filament_flush_temp))
    // Fast-purge flush temperature; consumed only when prime_volume_mode==pvmFast.
    ((ConfigOptionIntsNullable,        filament_flush_temp_fast))
    // BBS
    ((ConfigOptionBool,                scan_first_layer))
    ((ConfigOptionEnum<PowerLossRecoveryMode>, enable_power_loss_recovery))
    ((ConfigOptionBool,                enable_wrapping_detection))
    ((ConfigOptionInt,                 wrapping_detection_layers))
    ((ConfigOptionPoints,              wrapping_exclude_area))
    ((ConfigOptionPoints,              thumbnail_size))
    // ((ConfigOptionBool,                spaghetti_detector))
    ((ConfigOptionBool,                gcode_add_line_number))
    ((ConfigOptionBool,                high_precision_gcode))
    ((ConfigOptionBool,                bbl_bed_temperature_gcode))
    ((ConfigOptionEnum<GCodeFlavor>,   gcode_flavor))
    ((ConfigOptionBool,                gcode_skip_config_block))
    ((ConfigOptionFloat,               time_cost)) 
    ((ConfigOptionString,              layer_change_gcode))
    ((ConfigOptionString,              time_lapse_gcode))
    ((ConfigOptionString,              wrapping_detection_gcode))

    ((ConfigOptionFloat,               max_volumetric_extrusion_rate_slope))
    ((ConfigOptionFloat,               max_volumetric_extrusion_rate_slope_segment_length))
    ((ConfigOptionBool,                extrusion_rate_smoothing_external_perimeter_only))

    
    ((ConfigOptionPercents,            retract_before_wipe))
    // Orca
    ((ConfigOptionPercents,            retract_after_wipe))

    ((ConfigOptionFloats,              retraction_length))
    ((ConfigOptionFloats,              retract_length_toolchange))
    ((ConfigOptionInt,                 enable_long_retraction_when_cut))
    ((ConfigOptionFloats,              retraction_distances_when_cut))
    ((ConfigOptionBools,               long_retractions_when_cut))
    ((ConfigOptionFloatsNullable,      retraction_distances_when_ec))
    ((ConfigOptionBoolsNullable,       long_retractions_when_ec))
    ((ConfigOptionFloats,              z_hop))
    // BBS
    ((ConfigOptionEnumsGeneric,        z_hop_types))
    ((ConfigOptionFloats,              travel_slope))
    ((ConfigOptionFloats,              retract_lift_above))
    ((ConfigOptionFloats,              retract_lift_below))
    ((ConfigOptionEnumsGeneric,        retract_lift_enforce))
    ((ConfigOptionFloats,              retract_restart_extra))
    ((ConfigOptionFloats,              retract_restart_extra_toolchange))
    ((ConfigOptionFloats,              retraction_speed))
    ((ConfigOptionString,              file_start_gcode))
    ((ConfigOptionString,              machine_start_gcode))
    ((ConfigOptionStrings,             filament_start_gcode))
    ((ConfigOptionBool,                single_extruder_multi_material))
    ((ConfigOptionString,              lane_feeds))
    ((ConfigOptionBool,                manual_filament_change))
    // IDEX/IQEX (independent X extruder) — parallel printing support for IDEX/IQEX printers
    ((ConfigOptionBool,                is_imex))
    ((ConfigOptionBool,                imex_firmware_managed_zones))
    ((ConfigOptionInt,                 imex_gantry_count))
    ((ConfigOptionInt,                 imex_tools_per_gantry))
    ((ConfigOptionFloat,               imex_nozzle_clearance_x))
    ((ConfigOptionFloat,               imex_nozzle_clearance_y))
    ((ConfigOptionFloat,               imex_carriage_margin))
    ((ConfigOptionEnum<ImexToolLayout>, imex_tool_layout))
    ((ConfigOptionEnum<ImexVizTheme>,  imex_viz_theme))
    ((ConfigOptionStrings,             imex_mode_names))
    ((ConfigOptionStrings,             imex_mode_active_tools))
    ((ConfigOptionStrings,             imex_mode_gcodes))
    ((ConfigOptionBool,                single_extruder_multi_material_priming))
    ((ConfigOptionEnum<ToolChangeOrderingType>, toolchange_ordering))
    ((ConfigOptionString,              toolchange_cyclic_order))
    ((ConfigOptionBool,                toolchange_cyclic_first_layer))
    ((ConfigOptionBool,                toolchange_cyclic_reduce_purge))
    ((ConfigOptionBool,                wipe_tower_no_sparse_layers))
    ((ConfigOptionBool,                wipe_tower_sparse_layers_combination))
    ((ConfigOptionString,              change_filament_gcode))
    ((ConfigOptionString,              change_extrusion_role_gcode))
    ((ConfigOptionString,              process_change_extrusion_role_gcode))
    ((ConfigOptionStrings,             filament_change_extrusion_role_gcode))
    ((ConfigOptionFloatsNullable,      travel_speed))
    ((ConfigOptionFloatsNullable,      travel_speed_z))
    ((ConfigOptionString,              machine_pause_gcode))
    ((ConfigOptionString,              template_custom_gcode))
    //BBS
    ((ConfigOptionEnumsGenericNullable,nozzle_type))
    ((ConfigOptionInt,                 nozzle_hrc))
    ((ConfigOptionBool,                auxiliary_fan))
    ((ConfigOptionBool,                sync_auxiliary_fan_to_second_fan))
    ((ConfigOptionEnum<FanDirection>,  fan_direction))
    ((ConfigOptionBool,                support_air_filtration))
    ((ConfigOptionBool,                support_cooling_filter))
    ((ConfigOptionBool,                cooling_filter_enabled))
    ((ConfigOptionEnum<PrinterStructure>,printer_structure))
    ((ConfigOptionBool,                support_chamber_temp_control))
    ((ConfigOptionEnumsGeneric,        extruder_type))
    ((ConfigOptionEnumsGeneric,        nozzle_volume_type))
    ((ConfigOptionStrings,             extruder_ams_count))
    ((ConfigOptionStrings,             extruder_nozzle_stats))
    ((ConfigOptionInts,                printer_extruder_id))
    ((ConfigOptionInt,                 master_extruder_id))
    ((ConfigOptionStrings,             printer_extruder_variant))


    // SoftFever
    ((ConfigOptionBool,                use_firmware_retraction))
    ((ConfigOptionBool,                use_relative_e_distances))
    ((ConfigOptionBool,                accel_to_decel_enable))
    ((ConfigOptionPercent,             accel_to_decel_factor))
    ((ConfigOptionFloatsOrPercentsNullable, initial_layer_travel_speed))
    ((ConfigOptionFloatsOrPercentsNullable, initial_layer_travel_acceleration))
    ((ConfigOptionFloatsOrPercentsNullable, initial_layer_travel_jerk))
    ((ConfigOptionBool,                bbl_calib_mark_logo))
    ((ConfigOptionBool,                disable_m73))

    // Orca: mmu
    ((ConfigOptionFloat,               cooling_tube_retraction))
    ((ConfigOptionFloat,               cooling_tube_length))
    ((ConfigOptionBool,                high_current_on_filament_swap))
    ((ConfigOptionFloat,               parking_pos_retraction))
    ((ConfigOptionFloat,               extra_loading_move))
    ((ConfigOptionFloat,               machine_load_filament_time))
    ((ConfigOptionFloat,               machine_tool_change_time))
    ((ConfigOptionFloat,               machine_unload_filament_time))
    ((ConfigOptionFloats,              filament_loading_speed))
    ((ConfigOptionFloats,              filament_loading_speed_start))
    ((ConfigOptionFloats,              filament_unloading_speed))
    ((ConfigOptionFloats,              filament_unloading_speed_start))
    ((ConfigOptionFloats,              filament_toolchange_delay))
    ((ConfigOptionInts,                filament_cooling_moves))
    ((ConfigOptionFloats,              filament_cooling_initial_speed))
    ((ConfigOptionFloats,              filament_minimal_purge_on_wipe_tower))
    ((ConfigOptionFloatsNullable,      filament_cooling_before_tower))
    ((ConfigOptionFloats,              filament_tower_interface_pre_extrusion_dist))
    ((ConfigOptionFloats,              filament_tower_interface_pre_extrusion_length))
    ((ConfigOptionFloats,              filament_tower_ironing_area))
    ((ConfigOptionFloats,              filament_tower_interface_purge_volume))
    ((ConfigOptionInts,                filament_tower_interface_print_temp))
    ((ConfigOptionFloats,              filament_cooling_final_speed))
    ((ConfigOptionStrings,             filament_ramming_parameters))
    ((ConfigOptionBools,               filament_multitool_ramming))
    ((ConfigOptionFloats,              filament_multitool_ramming_volume))
    ((ConfigOptionFloats,              filament_multitool_ramming_flow))
    ((ConfigOptionFloats,              filament_stamping_loading_speed))
    ((ConfigOptionFloats,              filament_stamping_distance))
    ((ConfigOptionEnum<WipeTowerType>, wipe_tower_type))
    ((ConfigOptionBool,                purge_in_prime_tower))
    ((ConfigOptionBool,                enable_filament_ramming))
    ((ConfigOptionBool,                tool_change_on_wipe_tower))
    ((ConfigOptionBool,                wait_for_temp_on_wipe_tower))
    ((ConfigOptionBool,                support_multi_bed_types))
    ((ConfigOptionBool,                use_3mf))

    // Small Area Infill Flow Compensation
    ((ConfigOptionStrings,              small_area_infill_flow_compensation_model))

    ((ConfigOptionBool,                has_scarf_joint_seam))

    // Multi-nozzle + pre-heating + nozzle-change (nc) keys. Defaults are no-ops for existing
    // single-nozzle printers; new slicing paths gate on extruder_max_nozzle_count > 1.
    ((ConfigOptionFloat,               machine_hotend_change_time))
    ((ConfigOptionFloat,               machine_prepare_compensation_time))
    ((ConfigOptionBool,                enable_pre_heating))
    // Single extruder with a hotend rack (H3C): each rack hotend behaves as its own extruder.
    ((ConfigOptionBool,                handle_hotend_as_extruder))
    ((ConfigOptionFloatsNullable,      hotend_cooling_rate))
    // Orca: cooling rate once the hotend is parked on the rack (H3C). Nil => same as hotend_cooling_rate.
    ((ConfigOptionFloatsNullable,      hotend_cooling_rate_on_rack))
    ((ConfigOptionFloatsNullable,      hotend_heating_rate))
    ((ConfigOptionFloats,              filament_change_length_nc))
    ((ConfigOptionFloatsNullable,      filament_ramming_travel_time))
    ((ConfigOptionIntsNullable,        filament_pre_cooling_temperature))
    ((ConfigOptionFloatsNullable,      filament_ramming_volumetric_speed))
    ((ConfigOptionFloatsNullable,      filament_ramming_travel_time_nc))
    ((ConfigOptionIntsNullable,        filament_pre_cooling_temperature_nc))
    ((ConfigOptionBools,               filament_idle_travel_cooling_enabled))
    ((ConfigOptionStrings,             filament_prime_tower_speed_factor_curve))
    ((ConfigOptionFloatsNullable,      filament_ramming_volumetric_speed_nc))
    ((ConfigOptionFloatsNullable,      filament_retract_length_nc))
    ((ConfigOptionIntsNullable,        extruder_max_nozzle_count))
    // Per-slot rack model (H3C): nozzles per extruder, then flat per-installed-nozzle lists of volume
    // type, diameter and physical slot index. Empty or inconsistent lists mean "not provided".
    ((ConfigOptionInts,                extruder_nozzle_count))
    ((ConfigOptionEnumsGeneric,        extruder_nozzle_volume_type))
    ((ConfigOptionFloats,              extruder_nozzle_diameter))
    ((ConfigOptionInts,                extruder_nozzle_slot))
    // Printer flag: whether the printer offers the fast-purge mode selector.
    // Default false; no shipping profile sets it, so the fast-purge UI stays hidden.
    ((ConfigOptionBool,                support_fast_purge_mode))

    //ams chamber
    ((ConfigOptionStrings,  filament_dev_ams_drying_ams_limitations))
    ((ConfigOptionFloats,   filament_dev_ams_drying_temperature))
    ((ConfigOptionFloats,   filament_dev_ams_drying_time))
    ((ConfigOptionFloats,   filament_dev_ams_drying_heat_distortion_temperature))
    ((ConfigOptionFloats,   filament_dev_chamber_drying_bed_temperature))
    ((ConfigOptionFloats,   filament_dev_chamber_drying_time))
    ((ConfigOptionFloats,   filament_dev_drying_softening_temperature))
    ((ConfigOptionFloats,   filament_dev_drying_cooling_temperature))
)

// This object is mapped to Perl as Slic3r::Config::Print.
PRINT_CONFIG_CLASS_DERIVED_DEFINE(
    PrintConfig,
    (MachineEnvelopeConfig, GCodeConfig),

    // Build plate tilt for off-axis gravity support generation (printer-level setting).
    ((ConfigOptionFloat,               build_plate_tilt_x))
    ((ConfigOptionFloat,               build_plate_tilt_y))
    // Belt printer settings (printer-level).
    ((ConfigOptionBool,                belt_printer))
    ((ConfigOptionBool,                belt_printer_infinite_y))
    // Mesh rotation applied before slicing — the single source of truth for the
    // physical belt tilt.  Its angle + axis drive bed rendering, support gravity
    // tilt, the bed-exclusion projection, AND the post-slice machine-frame
    // transform (shear + scale, derived from the tilt angle; see
    // MachineFrameTransform).  Isometric (no distortion) on the mesh side; the
    // g-code back-transform inverts the rotation before the machine-frame stage.
    ((ConfigOptionEnum<BeltRotationAxis>, belt_slice_rotation))
    ((ConfigOptionFloat,                  belt_slice_rotation_angle))
    // Expert override: decouple the machine-frame tilt angle from the pre-slice
    // rotation angle.  When disabled, the machine frame uses belt_slice_rotation_angle.
    ((ConfigOptionBool,                   belt_frame_tilt_decouple))
    ((ConfigOptionFloat,                  belt_frame_tilt_angle))
    ((ConfigOptionEnum<RemapAxis>,  gcode_remap_x))
    ((ConfigOptionEnum<RemapAxis>,  gcode_remap_y))
    ((ConfigOptionEnum<RemapAxis>,  gcode_remap_z))
    ((ConfigOptionFloat,                          belt_support_floor_offset))
    // Width (machine X, across the belt) of the auto-generated belt purge prism.
    ((ConfigOptionFloat,                          belt_purge_tower_width))
    // Belt-printer-only "type" of purge tower: enables the auto-generated belt
    // purge prism (the belt replacement for the classic wipe/prime tower).
    ((ConfigOptionBool,                           enable_belt_purge_tower))
    //BBS
    ((ConfigOptionInts,               additional_cooling_fan_speed))
    ((ConfigOptionInts,               close_additional_fan_first_x_layers))
    ((ConfigOptionInts,               additional_fan_full_speed_layer))
    ((ConfigOptionFloats,             first_x_layer_fan_speed))
    ((ConfigOptionBool,               reduce_crossing_wall))
    ((ConfigOptionFloatOrPercent,     max_travel_detour_distance))
    ((ConfigOptionPoints,             printable_area))
    ((ConfigOptionPointsGroups,       extruder_printable_area))
    ((ConfigOptionBool,               support_parallel_printheads))
    ((ConfigOptionInt,                parallel_printheads_count))
    ((ConfigOptionStrings,            parallel_printheads_bed_exclude_areas))
    //BBS: add bed_exclude_area
    ((ConfigOptionPoints,             bed_exclude_area))
    ((ConfigOptionString,             bed_exclude_volumes))
    ((ConfigOptionEnum<BedExcludeVolumeMode>, bed_exclude_volume_mode))
    ((ConfigOptionStrings,            extruder_bed_exclude_volumes))
    ((ConfigOptionPoints,             head_wrap_detect_zone))
    // BBS
    ((ConfigOptionString,             bed_custom_texture))
    ((ConfigOptionString,             bed_custom_model))
    ((ConfigOptionEnum<BedType>,      curr_bed_type))
    ((ConfigOptionInts,               cool_plate_temp))
    ((ConfigOptionInts,               textured_cool_plate_temp))
    ((ConfigOptionInts,               supertack_plate_temp))
    ((ConfigOptionInts,               eng_plate_temp))
    ((ConfigOptionInts,               hot_plate_temp)) // hot is short for high temperature
    ((ConfigOptionInts,               textured_plate_temp))
    ((ConfigOptionInts,               supertack_plate_temp_initial_layer))
    ((ConfigOptionInts,               cool_plate_temp_initial_layer))
    ((ConfigOptionInts,               textured_cool_plate_temp_initial_layer))
    ((ConfigOptionInts,               eng_plate_temp_initial_layer))
    ((ConfigOptionInts,               hot_plate_temp_initial_layer)) // hot is short for high temperature
    ((ConfigOptionInts,               textured_plate_temp_initial_layer))
    ((ConfigOptionBools,              enable_overhang_bridge_fan))
    ((ConfigOptionInts,               overhang_fan_speed))
    ((ConfigOptionEnumsGeneric,       overhang_fan_threshold))
    ((ConfigOptionEnum<PrintSequence>,print_sequence))
    ((ConfigOptionEnum<PrintOrder>,   print_order))
    ((ConfigOptionInts,               first_layer_print_sequence))
    ((ConfigOptionInts,               other_layers_print_sequence))
    ((ConfigOptionInt,                other_layers_print_sequence_nums))
    ((ConfigOptionBools,              slow_down_for_layer_cooling))
    ((ConfigOptionInts,               close_fan_the_first_x_layers))
    ((ConfigOptionEnum<DraftShield>,  draft_shield))
    ((ConfigOptionFloat,              extruder_clearance_dist_to_rod))//BBS
    ((ConfigOptionFloat,              extruder_clearance_height_to_rod))//BBs
    ((ConfigOptionFloat,              extruder_clearance_height_to_lid))//BBS
    ((ConfigOptionFloat,              extruder_clearance_radius))
    ((ConfigOptionFloat,              nozzle_height))
    ((ConfigOptionStrings,            extruder_colour))
    ((ConfigOptionPoints,             extruder_offset))
    ((ConfigOptionBools,              reduce_fan_stop_start_freq))
    ((ConfigOptionBools,              dont_slow_down_outer_wall))
    ((ConfigOptionFloats,             fan_cooling_layer_time))
    ((ConfigOptionBools,              activate_air_filtration))
    ((ConfigOptionBools,              activate_air_filtration_during_print))
    ((ConfigOptionBools,              activate_air_filtration_on_completion))
    ((ConfigOptionInts,               during_print_exhaust_fan_speed))
    ((ConfigOptionInts,               complete_print_exhaust_fan_speed))
    ((ConfigOptionFloatOrPercent,     initial_layer_line_width))
    ((ConfigOptionFloatOrPercent,     initial_layer_infill_line_width))
    ((ConfigOptionFloats,             travel_short_distance_acceleration))
    ((ConfigOptionFloat,              initial_layer_print_height))
    ((ConfigOptionFloatsNullable,     initial_layer_speed))
    ((ConfigOptionFloatsOrPercentsNullable, initial_layer_volumetric_flow))

    //BBS
    ((ConfigOptionFloatsNullable,     initial_layer_infill_speed))
    ((ConfigOptionFloatsOrPercentsNullable, initial_layer_infill_volumetric_flow))
    ((ConfigOptionBool,               enable_volumetric_speeds))
    ((ConfigOptionInts,               nozzle_temperature_initial_layer))
    ((ConfigOptionInts,               full_fan_speed_layer))
    // ORCA: explicit override for the part cooling fan speed on the first printed layer.
    ((ConfigOptionInts,               initial_layer_fan_speed))
    ((ConfigOptionFloats,               fan_max_speed))
    ((ConfigOptionFloats,             extruder_layer_height))
    ((ConfigOptionFloats,             max_layer_height))
    ((ConfigOptionFloats,               fan_min_speed))
    ((ConfigOptionFloats,             min_layer_height))
    ((ConfigOptionFloat,              printable_height))
    ((ConfigOptionFloatsNullable,     extruder_printable_height))
    ((ConfigOptionPoint,              best_object_pos))
    ((ConfigOptionFloats,             slow_down_min_speed))
    ((ConfigOptionFloats,             nozzle_diameter))
    ((ConfigOptionBool,               reduce_infill_retraction))
    ((ConfigOptionBool,               ooze_prevention))
    ((ConfigOptionString,             filename_format))
    ((ConfigOptionStrings,            post_process))
    ((ConfigOptionStrings,            slicing_pipeline_plugin))
    ((ConfigOptionString,             print_plugin_config_overrides))
    ((ConfigOptionString,             printer_model))
    ((ConfigOptionFloat,              resolution))
    ((ConfigOptionFloats,             retraction_minimum_travel))
    ((ConfigOptionBools,              retract_when_changing_layer))
    ((ConfigOptionFloat,              skirt_distance))
    ((ConfigOptionInt,                skirt_height))
    ((ConfigOptionInt,                skirt_loops))
    ((ConfigOptionEnum<SkirtType>,    skirt_type))
    ((ConfigOptionFloat,              skirt_speed))
    ((ConfigOptionBool,               single_loop_draft_shield))
    ((ConfigOptionFloat,              min_skirt_length))
    ((ConfigOptionFloats,             slow_down_layer_time))
    ((ConfigOptionBool,               spiral_mode))
    ((ConfigOptionBool,               spiral_mode_smooth))
    ((ConfigOptionFloatOrPercent,     spiral_mode_max_xy_smoothing))
    ((ConfigOptionFloat,              spiral_finishing_flow_ratio))
    ((ConfigOptionFloat,              spiral_starting_flow_ratio))
    ((ConfigOptionInt,                standby_temperature_delta))
    ((ConfigOptionFloat,                preheat_time))
    ((ConfigOptionInt,                preheat_steps))
    ((ConfigOptionInts,               nozzle_temperature))
    ((ConfigOptionBools,              wipe))
    // BBS
    ((ConfigOptionInts,               nozzle_temperature_range_low))
    ((ConfigOptionInts,               nozzle_temperature_range_high))
    ((ConfigOptionFloats,             wipe_distance))
    ((ConfigOptionBool,               enable_mixed_color_sublayer))
    ((ConfigOptionBool,               enable_prime_tower))
    ((ConfigOptionBool,               prime_tower_enable_framework))
    // BBS: change wipe_tower_x and wipe_tower_y data type to floats to add partplate logic
    ((ConfigOptionFloats,             wipe_tower_x))
    ((ConfigOptionFloats,             wipe_tower_y))
    ((ConfigOptionFloat,              prime_tower_width))
    ((ConfigOptionFloat,              wipe_tower_per_color_wipe))
    ((ConfigOptionFloat,              wipe_tower_rotation_angle))
    ((ConfigOptionFloat,              prime_tower_brim_width))
    ((ConfigOptionPercent,            prime_tower_infill_gap))
    ((ConfigOptionFloat,              prime_tower_line_width))
    ((ConfigOptionFloat,              prime_tower_feedrate_factor))
    ((ConfigOptionBool,               prime_tower_line_ironing))
    ((ConfigOptionBool,               prime_tower_skip_points))
    ((ConfigOptionBool,               prime_tower_flat_ironing))
    // Prime tower options from Bambu Studio's multi-nozzle tower (H3C profiles set them).
    ((ConfigOptionFloat,              prime_tower_acceleration))
    ((ConfigOptionFloat,              prime_tower_feedrate_factor))
    ((ConfigOptionFloat,              prime_tower_ironing_speed))
    ((ConfigOptionBool,               prime_tower_line_ironing))
    ((ConfigOptionFloat,              prime_tower_line_width))
    ((ConfigOptionFloat,              prime_tower_ramming_line_width))
    ((ConfigOptionBool,               prime_tower_side_scrape))
    ((ConfigOptionFloat,              prime_tower_side_scrape_along_length))
    ((ConfigOptionEnum<SideScrapeFace>, prime_tower_side_scrape_face))
    ((ConfigOptionFloat,              prime_tower_side_scrape_height))
    ((ConfigOptionFloat,              prime_tower_side_scrape_length))
    ((ConfigOptionFloat,              prime_tower_side_scrape_point_spacing))
    ((ConfigOptionFloat,              prime_tower_side_scrape_speed))
    ((ConfigOptionFloat,              prime_tower_side_scrape_wall_gap))
    ((ConfigOptionFloat,              prime_tower_tail_slowdown_volume))
    ((ConfigOptionPercent,            prime_tower_tail_speed_factor))
    ((ConfigOptionBool,               enable_tower_interface_features))
    ((ConfigOptionBool,               enable_tower_interface_cooldown_during_tower))
    ((ConfigOptionFloat,              wipe_tower_bridging))
    ((ConfigOptionPercent,            wipe_tower_extra_flow))
    ((ConfigOptionFloats,             flush_volumes_matrix))
    ((ConfigOptionFloats,             flush_volumes_vector))

    // Orca: mmu support
    ((ConfigOptionFloat,              wipe_tower_cone_angle))
    ((ConfigOptionPercent,            wipe_tower_extra_spacing))
    ((ConfigOptionFloat,              wipe_tower_max_purge_speed))
    ((ConfigOptionBools,              filament_idle_travel_cooling_enabled))
    ((ConfigOptionPercent,            prime_tower_tail_speed_factor))
    ((ConfigOptionFloat,              prime_tower_tail_slowdown_volume))
    ((ConfigOptionFloat,              prime_tower_acceleration))
    ((ConfigOptionBool,               prime_tower_side_scrape))
    ((ConfigOptionEnum<SideScrapeFace>, prime_tower_side_scrape_face))
    ((ConfigOptionFloat,              prime_tower_side_scrape_length))
    ((ConfigOptionFloat,              prime_tower_side_scrape_height))
    ((ConfigOptionFloat,              prime_tower_side_scrape_speed))
    ((ConfigOptionFloat,              prime_tower_side_scrape_wall_gap))
    ((ConfigOptionFloat,              prime_tower_side_scrape_point_spacing))
    ((ConfigOptionFloat,              prime_tower_side_scrape_along_length))
    ((ConfigOptionEnum<WipeTowerWallType>,    wipe_tower_wall_type))
    ((ConfigOptionFloat,              wipe_tower_extra_rib_length))
    ((ConfigOptionFloat,              wipe_tower_rib_width))
    ((ConfigOptionBool,               wipe_tower_fillet_wall))
    ((ConfigOptionInt,                wipe_tower_filament))
    ((ConfigOptionFloats,             wiping_volumes_extruders))
    ((ConfigOptionInts,       idle_temperature))


    // BBS: wipe tower is only used for priming
    ((ConfigOptionFloat,              prime_volume))
    // Nozzle-change (nc) prime volume + pre-heat delta
    ((ConfigOptionFloats,             filament_prime_volume))
    ((ConfigOptionFloats,             filament_prime_volume_nc))
    ((ConfigOptionStrings,            filament_prime_tower_speed_factor_curve))
    ((ConfigOptionFloatsNullable,     filament_preheat_temperature_delta))
    ((ConfigOptionFloats,             min_temperature_when_ec))
    ((ConfigOptionFloats,             flush_multiplier))
    // Fast-purge mode. Kept out of the g-code config block (banned_keys in
    // GCode::append_full_config) so registering them leaves the shipping fleet's g-code byte-identical;
    // consumed only on the prime_volume_mode==pvmFast / pvmSaving branch (default pvmDefault = inert).
    ((ConfigOptionEnum<PrimeVolumeMode>, prime_volume_mode))
    ((ConfigOptionFloats,             flush_multiplier_fast))
    ((ConfigOptionFloat,              z_offset))
    // BBS: project filaments
    ((ConfigOptionFloats,             filament_colour_new))
    // BBS: not in any preset, calculated before slicing
    ((ConfigOptionFloatsNullable,     nozzle_volume))
    ((ConfigOptionPoints,             start_end_points))
    ((ConfigOptionEnum<TimelapseType>,    timelapse_type))
    // Corexy farthest-point timelapse (default false → inert for existing printers)
    ((ConfigOptionBool,               farthest_point_timelapse))
    ((ConfigOptionString,             thumbnails))
    // BBS: move from PrintObjectConfig
    ((ConfigOptionBool, independent_support_layer_height))
    ((ConfigOptionBool,               combine_brims))
    // SoftFever
    ((ConfigOptionPercents,            filament_shrink))
    ((ConfigOptionPercents,            filament_shrinkage_compensation_z))
    ((ConfigOptionBool,                gcode_label_objects))
    ((ConfigOptionBool,                exclude_object))
    ((ConfigOptionFloat,               exclude_object_tolerance))
    ((ConfigOptionBool,                gcode_overhangs))
    ((ConfigOptionFloats,             grab_length))
    ((ConfigOptionBool,                gcode_comments))
    ((ConfigOptionInt,                 slow_down_layers))
    ((ConfigOptionInts,                support_material_interface_fan_speed))
    ((ConfigOptionInts,                internal_bridge_fan_speed)) // ORCA: Add support for separate internal bridge fan speed control
    ((ConfigOptionInts,                ironing_fan_speed))
    // Orca: notes for profiles from PrusaSlicer
    ((ConfigOptionStrings,             filament_notes))
    ((ConfigOptionString,              notes))
    ((ConfigOptionString,              printer_notes))

    ((ConfigOptionBools,               activate_chamber_temp_control))
    ((ConfigOptionInts ,               chamber_temperature))
    ((ConfigOptionInts ,               chamber_minimal_temperature))

    // Orca: support adaptive bed mesh
    ((ConfigOptionFloat,               preferred_orientation))
    ((ConfigOptionPoint,               bed_mesh_min))
    ((ConfigOptionPoint,               bed_mesh_max))
    ((ConfigOptionPoint,               bed_mesh_probe_distance))
    ((ConfigOptionFloat,               adaptive_bed_mesh_margin))


)

// This object is mapped to Perl as Slic3r::Config::Full.
PRINT_CONFIG_CLASS_DERIVED_DEFINE0(
    FullPrintConfig,
    (PrintObjectConfig, PrintRegionConfig, PrintConfig)
)

// Validate the FullPrintConfig. Returns an empty string on success, otherwise an error message is returned.
std::map<std::string, std::string> validate(const FullPrintConfig &config, bool under_cli = false);

// ORCA: every numeric option in `config` whose value is outside the range its definition declares,
// as opt_key -> message.
std::map<std::string, std::string> validate_option_ranges(const ConfigBase &config);

PRINT_CONFIG_CLASS_DEFINE(
    SLAPrintConfig,
    ((ConfigOptionString,     filename_format))
)

PRINT_CONFIG_CLASS_DEFINE(
    SLAPrintObjectConfig,

    ((ConfigOptionFloat, layer_height))

    //Number of the layers needed for the exposure time fade [3;20]
    ((ConfigOptionInt,  faded_layers))/*= 10*/

    ((ConfigOptionFloat, slice_closing_radius))

    // Enabling or disabling support creation
    ((ConfigOptionBool,  supports_enable))

    // Diameter in mm of the pointing side of the head.
    ((ConfigOptionFloat, support_head_front_diameter))/*= 0.2*/

    // How much the pinhead has to penetrate the model surface
    ((ConfigOptionFloat, support_head_penetration))/*= 0.2*/

    // Width in mm from the back sphere center to the front sphere center.
    ((ConfigOptionFloat, support_head_width))/*= 1.0*/

    // Radius in mm of the support pillars.
    ((ConfigOptionFloat, support_pillar_diameter))/*= 0.8*/

    // The percentage of smaller pillars compared to the normal pillar diameter
    // which are used in problematic areas where a normal pilla cannot fit.
    ((ConfigOptionPercent, support_small_pillar_diameter_percent))

    // How much bridge (supporting another pinhead) can be placed on a pillar.
    ((ConfigOptionInt,   support_max_bridges_on_pillar))

    // How the pillars are bridged together
    ((ConfigOptionEnum<SLAPillarConnectionMode>, support_pillar_connection_mode))

    // Generate only ground facing supports
    ((ConfigOptionBool, support_buildplate_only))

    // TODO: unimplemented at the moment. This coefficient will have an impact
    // when bridges and pillars are merged. The resulting pillar should be a bit
    // thicker than the ones merging into it. How much thicker? I don't know
    // but it will be derived from this value.
    ((ConfigOptionFloat, support_pillar_widening_factor))

    // Radius in mm of the pillar base.
    ((ConfigOptionFloat, support_base_diameter))/*= 2.0*/

    // The height of the pillar base cone in mm.
    ((ConfigOptionFloat, support_base_height))/*= 1.0*/

    // The minimum distance of the pillar base from the model in mm.
    ((ConfigOptionFloat, support_base_safety_distance)) /*= 1.0*/

    // The default angle for connecting support sticks and junctions.
    ((ConfigOptionFloat, support_critical_angle))/*= 45*/

    // The max length of a bridge in mm
    ((ConfigOptionFloat, support_max_bridge_length))/*= 15.0*/

    // The max distance of two pillars to get cross linked.
    ((ConfigOptionFloat, support_max_pillar_link_distance))

    // The elevation in Z direction upwards. This is the space between the pad
    // and the model object's bounding box bottom. Units in mm.
    ((ConfigOptionFloat, support_object_elevation))/*= 5.0*/

    /////// Following options influence automatic support points placement:
    ((ConfigOptionInt, support_points_density_relative))
    ((ConfigOptionFloat, support_points_minimal_distance))

    // Now for the base pool (pad) /////////////////////////////////////////////

    // Enabling or disabling support creation
    ((ConfigOptionBool,  pad_enable))

    // The thickness of the pad walls
    ((ConfigOptionFloat, pad_wall_thickness))/*= 2*/

    // The height of the pad from the bottom to the top not considering the pit
    ((ConfigOptionFloat, pad_wall_height))/*= 5*/

    // How far should the pad extend around the contained geometry
    ((ConfigOptionFloat, pad_brim_size))

    // The greatest distance where two individual pads are merged into one. The
    // distance is measured roughly from the centroids of the pads.
    ((ConfigOptionFloat, pad_max_merge_distance))/*= 50*/

    // The smoothing radius of the pad edges
    // ((ConfigOptionFloat, pad_edge_radius))/*= 1*/;

    // The slope of the pad wall...
    ((ConfigOptionFloat, pad_wall_slope))

    // /////////////////////////////////////////////////////////////////////////
    // Zero elevation mode parameters:
    //    - The object pad will be derived from the model geometry.
    //    - There will be a gap between the object pad and the generated pad
    //      according to the support_base_safety_distance parameter.
    //    - The two pads will be connected with tiny connector sticks
    // /////////////////////////////////////////////////////////////////////////

    // Disable the elevation (ignore its value) and use the zero elevation mode
    ((ConfigOptionBool, pad_around_object))

    ((ConfigOptionBool, pad_around_object_everywhere))

    // This is the gap between the object bottom and the generated pad
    ((ConfigOptionFloat, pad_object_gap))

    // How far to place the connector sticks on the object pad perimeter
    ((ConfigOptionFloat, pad_object_connector_stride))

    // The width of the connectors sticks
    ((ConfigOptionFloat, pad_object_connector_width))

    // How much should the tiny connectors penetrate into the model body
    ((ConfigOptionFloat, pad_object_connector_penetration))

    // /////////////////////////////////////////////////////////////////////////
    // Model hollowing parameters:
    //   - Models can be hollowed out as part of the SLA print process
    //   - Thickness of the hollowed model walls can be adjusted
    //   -
    //   - Additional holes will be drilled into the hollow model to allow for
    //   - resin removal.
    // /////////////////////////////////////////////////////////////////////////

    ((ConfigOptionBool, hollowing_enable))

    // The minimum thickness of the model walls to maintain. Note that the
    // resulting walls may be thicker due to smoothing out fine cavities where
    // resin could stuck.
    ((ConfigOptionFloat, hollowing_min_thickness))

    // Indirectly controls the voxel size (resolution) used by openvdb
    ((ConfigOptionFloat, hollowing_quality))

    // Indirectly controls the minimum size of created cavities.
    ((ConfigOptionFloat, hollowing_closing_distance))
)

enum SLAMaterialSpeed { slamsSlow, slamsFast };

PRINT_CONFIG_CLASS_DEFINE(
    SLAMaterialConfig,

    ((ConfigOptionFloat,                       initial_layer_height))
    ((ConfigOptionFloat,                       bottle_cost))
    ((ConfigOptionFloat,                       bottle_volume))
    ((ConfigOptionFloat,                       bottle_weight))
    ((ConfigOptionFloat,                       material_density))
    ((ConfigOptionFloat,                       exposure_time))
    ((ConfigOptionFloat,                       initial_exposure_time))
    ((ConfigOptionFloats,                      material_correction))
    ((ConfigOptionFloat,                       material_correction_x))
    ((ConfigOptionFloat,                       material_correction_y))
    ((ConfigOptionFloat,                       material_correction_z))
    ((ConfigOptionEnum<SLAMaterialSpeed>,      material_print_speed))
)

PRINT_CONFIG_CLASS_DEFINE(
    SLAPrinterConfig,

    ((ConfigOptionEnum<PrinterTechnology>,    printer_technology))
    ((ConfigOptionPoints,                     printable_area))
    ((ConfigOptionFloat,                      printable_height))
    ((ConfigOptionFloat,                      display_width))
    ((ConfigOptionFloat,                      display_height))
    ((ConfigOptionInt,                        display_pixels_x))
    ((ConfigOptionInt,                        display_pixels_y))
    ((ConfigOptionEnum<SLADisplayOrientation>,display_orientation))
    ((ConfigOptionBool,                       display_mirror_x))
    ((ConfigOptionBool,                       display_mirror_y))
    ((ConfigOptionFloats,                     relative_correction))
    ((ConfigOptionFloat,                      relative_correction_x))
    ((ConfigOptionFloat,                      relative_correction_y))
    ((ConfigOptionFloat,                      relative_correction_z))
    ((ConfigOptionFloat,                      absolute_correction))
    ((ConfigOptionFloat,                      elefant_foot_compensation))
    ((ConfigOptionFloat,                      elefant_foot_min_width))
    ((ConfigOptionFloat,                      gamma_correction))
    ((ConfigOptionFloat,                      fast_tilt_time))
    ((ConfigOptionFloat,                      slow_tilt_time))
    ((ConfigOptionFloat,                      area_fill))
    ((ConfigOptionFloat,                      min_exposure_time))
    ((ConfigOptionFloat,                      max_exposure_time))
    ((ConfigOptionFloat,                      min_initial_exposure_time))
    ((ConfigOptionFloat,                      max_initial_exposure_time))
)

PRINT_CONFIG_CLASS_DERIVED_DEFINE0(
    SLAFullPrintConfig,
    (SLAPrinterConfig, SLAPrintConfig, SLAPrintObjectConfig, SLAMaterialConfig)
)

#undef STATIC_PRINT_CONFIG_CACHE
#undef STATIC_PRINT_CONFIG_CACHE_BASE
#undef STATIC_PRINT_CONFIG_CACHE_DERIVED
#undef PRINT_CONFIG_CLASS_ELEMENT_DEFINITION
#undef PRINT_CONFIG_CLASS_ELEMENT_VISIT
#undef PRINT_CONFIG_CLASS_ELEMENT_VISIT_SELF
#undef PRINT_CONFIG_CLASS_COMMON_BODY
#undef PRINT_CONFIG_CLASS_DEFINE
#undef PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST
#undef PRINT_CONFIG_CLASS_DERIVED_CLASS_LIST_ITEM
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE0
#undef PRINT_CONFIG_CLASS_DERIVED_DEFINE1
#undef PRINT_CONFIG_CLASS_DERIVED_HASH
#undef PRINT_CONFIG_CLASS_DERIVED_EQUAL
#undef PRINT_CONFIG_CLASS_DERIVED_INITCACHE_ITEM
#undef PRINT_CONFIG_CLASS_DERIVED_INITCACHE
#undef PRINT_CONFIG_CLASS_DERIVED_INITIALIZER
#undef PRINT_CONFIG_CLASS_DERIVED_INITIALIZER_ITEM

class CLIActionsConfigDef : public ConfigDef
{
public:
    CLIActionsConfigDef();
};

class CLITransformConfigDef : public ConfigDef
{
public:
    CLITransformConfigDef();
};

class CLIMiscConfigDef : public ConfigDef
{
public:
    CLIMiscConfigDef();
};

typedef std::string t_custom_gcode_key;
// This map containes list of specific placeholders for each custom G-code, if any exist
const std::map<t_custom_gcode_key, t_config_option_keys>& custom_gcode_specific_placeholders();

// Next classes define placeholders used by GUI::EditGCodeDialog.

class ReadOnlySlicingStatesConfigDef : public ConfigDef
{
public:
    ReadOnlySlicingStatesConfigDef();
};

class ReadWriteSlicingStatesConfigDef : public ConfigDef
{
public:
    ReadWriteSlicingStatesConfigDef();
};

class OtherSlicingStatesConfigDef : public ConfigDef
{
public:
    OtherSlicingStatesConfigDef();
};

class PrintStatisticsConfigDef : public ConfigDef
{
public:
    PrintStatisticsConfigDef();
};

class ObjectsInfoConfigDef : public ConfigDef
{
public:
    ObjectsInfoConfigDef();
};

class DimensionsConfigDef : public ConfigDef
{
public:
    DimensionsConfigDef();
};

class TemperaturesConfigDef : public ConfigDef
{
public:
    TemperaturesConfigDef();
};

class TimestampsConfigDef : public ConfigDef
{
public:
    TimestampsConfigDef();
};

class OtherPresetsConfigDef : public ConfigDef
{
public:
    OtherPresetsConfigDef();
};

// This classes defines all custom G-code specific placeholders.
class CustomGcodeSpecificConfigDef : public ConfigDef
{
public:
    CustomGcodeSpecificConfigDef();
};
extern const CustomGcodeSpecificConfigDef    custom_gcode_specific_config_def;

// This class defines the command line options representing actions.
extern const CLIActionsConfigDef    cli_actions_config_def;

// This class defines the command line options representing transforms.
extern const CLITransformConfigDef  cli_transform_config_def;

// This class defines all command line options that are not actions or transforms.
extern const CLIMiscConfigDef       cli_misc_config_def;

class DynamicPrintAndCLIConfig : public DynamicPrintConfig
{
public:
    DynamicPrintAndCLIConfig() {}
    DynamicPrintAndCLIConfig(const DynamicPrintAndCLIConfig &other) : DynamicPrintConfig(other) {}

    // Overrides ConfigBase::def(). Static configuration definition. Any value stored into this ConfigBase shall have its definition here.
    const ConfigDef*        def() const override { return &s_def; }

    // Verify whether the opt_key has not been obsoleted or renamed.
    // Both opt_key and value may be modified by handle_legacy().
    // If the opt_key is no more valid in this version of Slic3r, opt_key is cleared by handle_legacy().
    // handle_legacy() is called internally by set_deserialize().
    void                    handle_legacy(t_config_option_key &opt_key, std::string &value) const override;

private:
    class PrintAndCLIConfigDef : public ConfigDef
    {
    public:
        PrintAndCLIConfigDef() {
            this->options.insert(print_config_def.options.begin(), print_config_def.options.end());
            this->options.insert(cli_actions_config_def.options.begin(), cli_actions_config_def.options.end());
            this->options.insert(cli_transform_config_def.options.begin(), cli_transform_config_def.options.end());
            this->options.insert(cli_misc_config_def.options.begin(), cli_misc_config_def.options.end());
            for (const auto &kvp : this->options)
                this->by_serialization_key_ordinal[kvp.second.serialization_key_ordinal] = &kvp.second;
        }
        // Do not release the default values, they are handled by print_config_def & cli_actions_config_def / cli_transform_config_def / cli_misc_config_def.
        ~PrintAndCLIConfigDef() { this->options.clear(); }
    };
    static PrintAndCLIConfigDef s_def;
};

bool is_XL_printer(const DynamicPrintConfig &cfg);
bool is_XL_printer(const PrintConfig &cfg);

// The area every extruder can reach: the whole bed when no extruder has an area of its own, and empty
// when the extruder areas do not overlap.
Polygon get_shared_poly(const std::vector<Pointfs>& extruder_polys, const Pointfs& bed);
// The bed to place objects on. With use_share it is the shared area, or the whole bed when there is none.
Points get_bed_shape(const DynamicPrintConfig &cfg, bool use_share = true);
Points get_bed_shape(const PrintConfig &cfg, bool use_share = false);
Points get_bed_shape(const SLAPrinterConfig &cfg);
struct BedExcludeRegion {
    enum class Purpose {
        MaterialKeepout,
        CollisionVolume
    };

    Polygon polygon;
    double  z_min { 0.0 };
    double  z_max { 0.0 };
    Purpose purpose { Purpose::MaterialKeepout };
    bool    has_z_range { false };

    bool is_collision_volume() const { return purpose == Purpose::CollisionVolume; }
};
std::vector<BedExcludeRegion> get_bed_excluded_regions(const DynamicPrintConfig& cfg);
std::vector<BedExcludeRegion> get_bed_excluded_regions(const PrintConfig& cfg);
std::vector<BedExcludeRegion> get_bed_excluded_regions(const DynamicPrintConfig &cfg, size_t extruder_id);
std::vector<BedExcludeRegion> get_bed_excluded_regions(const PrintConfig &cfg, size_t extruder_id);
std::vector<std::vector<BedExcludeRegion>> get_bed_excluded_regions_by_extruder(const DynamicPrintConfig &cfg);
std::vector<std::vector<BedExcludeRegion>> get_bed_excluded_regions_by_extruder(const PrintConfig &cfg);
// Resolve the nozzle whose exclusion regions apply to a filament. Filament
// and return ids are 0-based. Returns -1 while the slicer's automatic grouping
// has no concrete assignment.
int bed_exclusion_extruder_for_filament(size_t filament_id, const std::vector<int> &configured_map,
                                        FilamentMapMode map_mode, bool filament_map_assigns_tools, bool automatic_map_resolved,
                                        size_t extruder_count);
bool is_bed_exclusion_volume_syntax(const std::string &value);
// Allow legacy compound bed exclusion paths with repeated vertices and
// retraced edges. Reject zero-area paths and proper edge crossings.
bool is_valid_bed_exclude_area(const Pointfs &points);
bool is_valid_bed_exclude_volumes_string(const std::string &value, double printable_height);
// Add shared definitions without replacing existing volumes or changing the
// configured multi-nozzle mode. In individual mode the new definitions are
// applied to every physical extruder.
void append_bed_exclude_volumes(DynamicPrintConfig &config, const std::string &definition);
bool has_bed_exclude_volumes(const DynamicPrintConfig &cfg);
bool has_bed_exclude_volumes(const PrintConfig &cfg);
BedExcludeVolumeMode active_bed_exclude_volume_mode(const DynamicPrintConfig &cfg);
BedExcludeVolumeMode active_bed_exclude_volume_mode(const PrintConfig &cfg);
Slic3r::Polygons get_bed_excluded_area(const PrintConfig& cfg);
Slic3r::Polygon get_bed_shape_with_excluded_area(const PrintConfig& cfg, bool use_share = false);
bool has_skirt(const DynamicPrintConfig& cfg);
float get_real_skirt_dist(const DynamicPrintConfig& cfg);

// ModelConfig is a wrapper around DynamicPrintConfig with an addition of a timestamp.
// Each change of ModelConfig is tracked by assigning a new timestamp from a global counter.
// The counter is used for faster synchronization of the background slicing thread
// with the front end by skipping synchronization of equal config dictionaries.
// The global counter is also used for avoiding unnecessary serialization of config
// dictionaries when taking an Undo snapshot.
//
// The global counter is NOT thread safe, therefore it is recommended to use ModelConfig from
// the main thread only.
//
// As there is a global counter and it is being increased with each change to any ModelConfig,
// if two ModelConfig dictionaries differ, they should differ with their timestamp as well.
// Therefore copying the ModelConfig including its timestamp is safe as there is no harm
// in having multiple ModelConfig with equal timestamps as long as their dictionaries are equal.
//
// The timestamp is used by the Undo/Redo stack. As zero timestamp means invalid timestamp
// to the Undo/Redo stack (zero timestamp means the Undo/Redo stack needs to serialize and
// compare serialized data for differences), zero timestamp shall never be used.
// Timestamp==1 shall only be used for empty dictionaries.
class ModelConfig
{
public:
    // Following method clears the config and increases its timestamp, so the deleted
    // state is considered changed from perspective of the undo/redo stack.
    void         reset() { m_data.clear(); touch(); }

    void         assign_config(const ModelConfig &rhs) {
        if (m_timestamp != rhs.m_timestamp) {
            m_data      = rhs.m_data;
            m_timestamp = rhs.m_timestamp;
        }
    }
    void         assign_config(ModelConfig &&rhs) {
        if (m_timestamp != rhs.m_timestamp) {
            m_data      = std::move(rhs.m_data);
            m_timestamp = rhs.m_timestamp;
            rhs.reset();
        }
    }

    // Modification of the ModelConfig is not thread safe due to the global timestamp counter!
    // Don't call modification methods from the back-end!
    // Assign methods don't assign if src==dst to not having to bump the timestamp in case they are equal.
    void         assign_config(const DynamicPrintConfig &rhs)  { if (m_data != rhs) { m_data = rhs; this->touch(); } }
    void         assign_config(DynamicPrintConfig &&rhs)       { if (m_data != rhs) { m_data = std::move(rhs); this->touch(); } }
    void         apply(const ModelConfig &other, bool ignore_nonexistent = false) { this->apply(other.get(), ignore_nonexistent); }
    void         apply(const ConfigBase &other, bool ignore_nonexistent = false) { m_data.apply_only(other, other.keys(), ignore_nonexistent); this->touch(); }
    void         apply_only(const ModelConfig &other, const t_config_option_keys &keys, bool ignore_nonexistent = false) { this->apply_only(other.get(), keys, ignore_nonexistent); }
    void         apply_only(const ConfigBase &other, const t_config_option_keys &keys, bool ignore_nonexistent = false) { m_data.apply_only(other, keys, ignore_nonexistent); this->touch(); }
    bool         set_key_value(const std::string &opt_key, ConfigOption *opt) { bool out = m_data.set_key_value(opt_key, opt); this->touch(); return out; }
    template<typename T>
    void         set(const std::string &opt_key, T value) { m_data.set(opt_key, value, true); this->touch(); }
    void         set_deserialize(const t_config_option_key &opt_key, const std::string &str, ConfigSubstitutionContext &substitution_context, bool append = false)
        { m_data.set_deserialize(opt_key, str, substitution_context, append); this->touch(); }
    bool         erase(const t_config_option_key &opt_key) { bool out = m_data.erase(opt_key); if (out) this->touch(); return out; }

    // Getters are thread safe.
    // The following implicit conversion breaks the Cereal serialization.
//    operator const DynamicPrintConfig&() const throw() { return this->get(); }
    const DynamicPrintConfig&   get() const throw() { return m_data; }
    bool                        empty() const throw() { return m_data.empty(); }
    size_t                      size() const throw() { return m_data.size(); }
    auto                        cbegin() const { return m_data.cbegin(); }
    auto                        cend() const { return m_data.cend(); }
    t_config_option_keys        keys() const { return m_data.keys(); }
    bool                        has(const t_config_option_key &opt_key) const { return m_data.has(opt_key); }
    const ConfigOption*         option(const t_config_option_key &opt_key) const { return m_data.option(opt_key); }
    int                         opt_int(const t_config_option_key &opt_key) const { return m_data.opt_int(opt_key); }
    int                         extruder() const { return opt_int("extruder"); }
    double opt_float(const t_config_option_key &opt_key) const {
      return m_data.opt_float(opt_key);
    }
    double get_abs_value(const t_config_option_key &opt_key) const {
      return m_data.get_abs_value(opt_key);
    }
    std::string                 opt_serialize(const t_config_option_key &opt_key) const { return m_data.opt_serialize(opt_key); }

    // Return an optional timestamp of this object.
    // If the timestamp returned is non-zero, then the serialization framework will
    // only save this object on the Undo/Redo stack if the timestamp is different
    // from the timestmap of the object at the top of the Undo / Redo stack.
    virtual uint64_t    timestamp() const throw() { return m_timestamp; }
    bool                timestamp_matches(const ModelConfig &rhs) const throw() { return m_timestamp == rhs.m_timestamp; }
    // Not thread safe! Should not be called from other than the main thread!
    void                touch() { m_timestamp = ++ s_last_timestamp; }

private:
    friend class cereal::access;
    template<class Archive> void serialize(Archive& ar) { ar(m_timestamp); ar(m_data); }

    uint64_t                    m_timestamp { 1 };
    DynamicPrintConfig          m_data;

    static uint64_t             s_last_timestamp;
};

// const std::vector<double> &fv_matrix:  origin matrix from json
// size_t extruder_id: -1 means single-nozzle for old file, 0 means the 1st extruder, 1 means the 2nd extruder
template<class T>
static std::vector<T> get_flush_volumes_matrix(const std::vector<T> &fv_matrix, size_t extruder_id = -1, size_t nozzle_nums = 1)
{
    if (extruder_id != -1 && nozzle_nums != 1) {
        return std::vector<T>(fv_matrix.begin() + size_t(fv_matrix.size() / nozzle_nums * extruder_id + EPSILON),
                                   fv_matrix.begin() + size_t(fv_matrix.size() / nozzle_nums * (extruder_id + 1) + EPSILON));
    }
    return fv_matrix;
}

// std::vector<double> &out_matrix:
// const std::vector<double> &fv_matrix: the matrix of one nozzle
// size_t extruder_id: -1 means single-nozzle for old file, 0 means the 1st extruder, 1 means the 2nd extruder
template<class T>
static void set_flush_volumes_matrix(std::vector<T> &out_matrix, const std::vector<T> &fv_matrix, size_t extruder_id = -1, size_t nozzle_nums = 1)
{
    bool is_multi_extruder = false;
    if (extruder_id != -1 && nozzle_nums != 1) {
        std::copy(fv_matrix.begin(), fv_matrix.end(), out_matrix.begin() + size_t(out_matrix.size() / nozzle_nums * extruder_id + EPSILON));
    }
    else {
        out_matrix = std::vector<T>(fv_matrix.begin(), fv_matrix.end());
    }
}

template<class T>
static bool has_zero_flush_volume_for_used_filaments(const std::vector<T> &fv_matrix,
                                                      const std::vector<T> &flush_multipliers,
                                                      const std::vector<int> &used_filaments)
{
    if (used_filaments.size() < 2 || flush_multipliers.empty())
        return false;

    if (fv_matrix.size() % flush_multipliers.size() != 0)
        return false;

    const size_t matrix_len = fv_matrix.size() / flush_multipliers.size();
    const size_t row_len    = size_t(std::sqrt(double(matrix_len)));
    if (row_len < 2 || row_len * row_len != matrix_len)
        return false;

    std::vector<int> filtered_filaments;
    filtered_filaments.reserve(used_filaments.size());
    for (int filament_id : used_filaments) {
        if (filament_id <= 0 || filament_id > int(row_len))
            continue;
        if (std::find(filtered_filaments.begin(), filtered_filaments.end(), filament_id) == filtered_filaments.end())
            filtered_filaments.push_back(filament_id);
    }
    if (filtered_filaments.size() < 2)
        return false;

    for (T multiplier : flush_multipliers) {
        if (multiplier == 0)
            return true;
    }

    for (size_t nozzle_idx = 0; nozzle_idx < flush_multipliers.size(); nozzle_idx++) {
        const size_t block_offset = nozzle_idx * matrix_len;
        for (int from_id : filtered_filaments) {
            for (int to_id : filtered_filaments) {
                if (from_id == to_id)
                    continue;

                const size_t matrix_idx = block_offset + size_t(from_id - 1) * row_len + size_t(to_id - 1);
                if (matrix_idx < fv_matrix.size() && fv_matrix[matrix_idx] == 0)
                    return true;
            }
        }
    }

    return false;
}

size_t get_extruder_index(const GCodeConfig& config, unsigned int filament_id);
// Whether a filament whose filament_printable value is printable may print on an extruder (0-based). The value
// has one bit per extruder, and one with no bit past the second, such as the default 3, leaves every extruder past
// the second printable.
bool filament_printable_on_extruder(int printable, int extruder_id);

// The extruder (1-based) filament_map gives a filament (1-based, with an entry in filament_map), where in the automatic
// modes a filament on an extruder its filament_printable bars starts on one it allows, of the same nozzle diameter if
// there is one.
int starting_extruder_for_filament(const PrintConfig& config, int filament_id);
// filament_map with starting_extruder_for_filament() for each filament.
std::vector<int> starting_filament_map(const PrintConfig& config);

// The nozzle diameter of the extruder starting_filament_map() gives a filament (1-based) when assigns_tools
// (Print::filament_map_assigns_tools()) is set, and of extruder n for filament n otherwise.
double nozzle_diameter_for_filament(const PrintConfig& config, int filament_id, bool assigns_tools);

// Height-range modifier: layer Z inside [min, max), matching slice_volume band selection.
inline bool layer_z_in_height_range(double z, const std::pair<coordf_t, coordf_t> &layer_height_range)
{
    return z >= layer_height_range.first - EPSILON && z < layer_height_range.second - EPSILON;
}

// Height-range modifier: true when DynamicPrintConfig enables per-band spiral vase.
inline bool dynamic_config_range_spiral_mode(const DynamicPrintConfig *cfg)
{
    if (cfg == nullptr)
        return false;
    const ConfigOptionBool *opt = cfg->option<ConfigOptionBool>("range_spiral_mode");
    return opt != nullptr && opt->value;
}

// Project-only switch. Missing keys in older projects mean single diameter.
bool multi_nozzle_diameter_mode_enabled(const ConfigOptionResolver &config);
// Studio: the global support z gaps of multi-diameter mode live on the project config under these keys, not in the
// process preset. -1 (or anything below 0) is auto: the gap follows the nozzle of the support filament.
inline constexpr const char *project_support_top_z_distance_key    = "project_support_top_z_distance";
inline constexpr const char *project_support_bottom_z_distance_key = "project_support_bottom_z_distance";
// The project key standing in for support_top_z_distance / support_bottom_z_distance, nullptr for other keys.
const char *project_support_z_distance_key(const std::string &opt_key);
// The project gap for support_top_z_distance / support_bottom_z_distance, or -1 for auto (or no such key).
double project_support_z_distance(const ConfigOptionResolver &config, const std::string &opt_key);
// Scaling factor of the coordinates a printer is sliced with. Bambu Studio 2.9.2 computes on a 10 nm grid
// (SCALING_FACTOR 1e-5), Orca on a 1 nm grid, and the tree support generators take discrete decisions (branch
// merges, wall counts, vertex count limits, the vertex density of round offsets) that fall differently on the two.
// A hotend rack printer (handle_hotend_as_extruder) is sliced on the grid of Bambu Studio, every other printer
// keeps the factor it has. The factor is a global: the caller sets it before anything of the job is scaled.
double printer_scaling_factor(const ConfigBase &printer_config, double current_scaling_factor);
bool supports_multi_nozzle_diameter_mode(const ConfigBase &config);
inline constexpr const char *canonical_multi_nozzle_printer_variant() { return "0.4"; }
std::string process_nozzle_diameter_mode_tag(const ConfigBase &config);
std::string printer_nozzle_diameter_mode_tag(const ConfigBase &config);

double multi_nozzle_retraction_length(const ConfigBase &config, double nozzle_diameter, ExtruderType extruder_type, double preset_value);
double multi_nozzle_ironing_inset(const ConfigBase &config, double nozzle_diameter, double preset_value);
int    multi_nozzle_wall_loops(const ConfigBase &config, double nozzle_diameter, int preset_value);
int    multi_nozzle_top_shell_layers(const ConfigBase &config, double nozzle_diameter, int preset_value);
double multi_nozzle_top_shell_thickness(const ConfigBase &config, double nozzle_diameter, double preset_value);
int    multi_nozzle_bottom_shell_layers(const ConfigBase &config, double nozzle_diameter, int preset_value);
double multi_nozzle_bottom_shell_thickness(const ConfigBase &config, double nozzle_diameter, double preset_value);
int    multi_nozzle_top_color_penetration_layers(const ConfigBase &config, double nozzle_diameter, int preset_value);
int    multi_nozzle_bottom_color_penetration_layers(const ConfigBase &config, double nozzle_diameter, int preset_value);
double multi_nozzle_support_top_z_distance(const ConfigBase &config, double nozzle_diameter, double preset_value);
double multi_nozzle_support_bottom_z_distance(const ConfigBase &config, double nozzle_diameter, double preset_value);
double multi_nozzle_prime_tower_line_width(const ConfigBase &config, double nozzle_diameter, double preset_value);
double multi_nozzle_prime_tower_ramming_line_width(const ConfigBase &config, double nozzle_diameter, double preset_value);
double multi_nozzle_prime_tower_feedrate_factor(const ConfigBase &config, double nozzle_diameter, double preset_value);

double primary_nozzle_diameter(const ConfigBase &config);
double layer_grid_nozzle_diameter(const ConfigBase &config);
int layer_grid_subdivision(const ConfigBase &config);
float nozzle_diameter_for_filament(const ConfigBase &config, unsigned int filament_id);
float nozzle_diameter_for_filament(const PrintConfig &config, unsigned int filament_id);
// First layer line width of multi-diameter mode on such a printer, authored for the 0.4 nozzle of the process preset.
inline constexpr double multi_nozzle_initial_layer_line_width = 0.42;
bool uses_multi_nozzle_initial_layer_line_width(const ConfigBase &printer_config, bool multi_nozzle_diameter_mode);

// Checks explicit selections against installed, healthy slots, including the TPU285 path.
// Returns an untranslated message, or empty when the selections are valid. Inert when off.
std::string validate_multi_nozzle_selections(const ConfigBase &config, const std::vector<unsigned int> &filaments);

// physical_extruder_map has one entry per LOGICAL extruder -- the index space of
// nozzle_diameter -- with each value a physical extruder index. It is NOT derivable from
// printer_extruder_id, which is indexed by variant slot (one entry per extruder+variant pair):
// an X1 Carbon has one nozzle and printer_extruder_id {1,1}, an H2D two nozzles and {1,1,2,2,2}.
//
// The setting belongs to every printer, not only IMEX ones: the single-element default is what
// any multi-nozzle profile that never sets it (a Snapmaker U1, say) carries, so reading it raw by
// logical extruder runs past its end. GUI and device-side readers go through this helper (or its
// PresetBundle overload in PresetBundle.hpp); the non-IMEX G-code paths read the raw value on
// purpose (see the is_imex gate in PrintApply.cpp).
//
// A profile has authored a map only when its length matches nozzle_count; otherwise the identity
// is returned, the default upstream's printer sync starts from before it applies an authored map.
ConfigOptionInts effective_physical_extruder_map(const ConfigOptionInts* explicit_pem, int nozzle_count);

// One entry of lane_feeds, with the toolhead the lane feeds and the position on it, both 1-based, and position 0 for an
// entry that names none.
struct LaneFeed
{
    int toolhead = 0;
    int position = 0;

    bool operator==(const LaneFeed &rhs) const { return toolhead == rhs.toolhead && position == rhs.position; }
};
// The lanes of a lane_feeds text, each entry a toolhead as in "1,1,2,3,4" or a toolhead and a position on it as in
// "1:3", given the position count of each toolhead; empty when the text is blank, has more than MAXIMUM_EXTRUDER_NUMBER
// entries, or an entry names no toolhead of the printer, no position of the toolhead, or a position on a toolhead that
// holds one nozzle.
std::vector<LaneFeed> parse_lane_feed_list(const std::string &text, const std::vector<int> &positions_of_toolhead);
// The lane_feeds text that parse_lane_feed_list() reads as lanes.
std::string lane_feed_list_text(const std::vector<LaneFeed> &lanes);
// The toolhead (1-based) of each lane of a list of plain entries, so "1,1,2,3,4" is {1,1,2,3,4}; empty when the text
// is blank, has more than MAXIMUM_EXTRUDER_NUMBER entries, an entry is not an integer in 1..toolhead_count, or an entry
// names a position.
std::vector<int> parse_lane_feeds(const std::string &text, int toolhead_count);
// The filaments among filament_indices that each toolhead (1-based) prints, for toolheads that print more than one.
std::map<int, std::vector<size_t>> filaments_sharing_a_toolhead(const std::vector<int> &toolheads, const std::vector<size_t> &filament_indices);

} // namespace Slic3r

// Serialization through the Cereal library
namespace cereal {
    // Let cereal know that there are load / save non-member functions declared for DynamicPrintConfig, ignore serialize / load / save from parent class DynamicConfig.
    template <class Archive> struct specialize<Archive, Slic3r::DynamicPrintConfig, cereal::specialization::non_member_load_save> {};

    template<class Archive> void load(Archive& archive, Slic3r::DynamicPrintConfig &config)
    {
        size_t cnt;
        archive(cnt);
        config.clear();
        for (size_t i = 0; i < cnt; ++ i) {
            size_t serialization_key_ordinal;
            archive(serialization_key_ordinal);
            assert(serialization_key_ordinal > 0);
            auto it = Slic3r::print_config_def.by_serialization_key_ordinal.find(serialization_key_ordinal);
            if (it == Slic3r::print_config_def.by_serialization_key_ordinal.end())
                throw std::runtime_error("VendorCache: unknown serialization_key_ordinal " + std::to_string(serialization_key_ordinal) + " - cache is stale");
            config.set_key_value(it->second->opt_key, it->second->load_option_from_archive(archive));
        }
    }

    template<class Archive> void save(Archive& archive, const Slic3r::DynamicPrintConfig &config)
    {
        size_t cnt = config.size();
        archive(cnt);
        for (auto it = config.cbegin(); it != config.cend(); ++it) {
            const Slic3r::ConfigOptionDef* optdef = Slic3r::print_config_def.get(it->first);
            assert(optdef != nullptr);
            assert(optdef->serialization_key_ordinal > 0);
            archive(optdef->serialization_key_ordinal);
            optdef->save_option_to_archive(archive, it->second.get());
        }
    }
}

#endif
