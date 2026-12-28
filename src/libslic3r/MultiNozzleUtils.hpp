#ifndef MULTI_NOZZLE_UTILS_HPP
#define MULTI_NOZZLE_UTILS_HPP

#include <string>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include "PrintConfig.hpp"

// Multi-nozzle support types.
// Declares the filament-grouping result types the slicing pipeline needs, plus the analytic
// filament-change-time model (FilamentChangeTimeParams, NozzleStatusRecorder,
// FilamentChangeSimResult, simulate_filament_change_time) — self-contained analytic code that
// never touches the time estimator; its first consumer is the filament_group golden harness.
// The gcode.3mf serialization surface lives here too: NozzleInfo/NozzleGroupInfo
// serialize+deserialize, the device-side StaticNozzleGroupResult,
// load_nozzle_infos_with_compatibility (the backward-compat 3mf reader) and
// LayeredNozzleGroupResult::estimate_seq_flush_weight. The change-time-tuning helpers
// calc_filament_change_gap_for_assignment / find_optimal_physical_assignment (used only by the
// AMS pre-load optimizer, a later feature) are not implemented here.

namespace Slic3r {
struct FilamentInfo; // Slic3r::FilamentInfo (ProjectTask.hpp) — consumed by StaticNozzleGroupResult / the 3mf reader
struct MachineTopology;
namespace FilamentGroupUtils { struct NozzleLoadedFilamentInfo; }
namespace MultiNozzleUtils {

// Information about a single logical nozzle.
struct NozzleInfo
{
    std::string      diameter;
    NozzleVolumeType volume_type;
    int              extruder_id{-1}; // logical extruder id
    int              group_id{-1};    // logical nozzle id
    bool             installed{true}; // false: the physical slot holds no usable nozzle; never assign to it

    std::string serialize() const;

    bool operator<(const NozzleInfo& other) const {
        if(group_id != other.group_id) return group_id < other.group_id;
        if(extruder_id != other.extruder_id) return extruder_id < other.extruder_id;
        if(volume_type != other.volume_type) return volume_type < other.volume_type;
        return diameter < other.diameter;
    }
};

// A group of identical nozzles on one extruder (diameter + volume type + count).
struct NozzleGroupInfo
{
    std::string      diameter;
    NozzleVolumeType volume_type;
    int              extruder_id;
    int              nozzle_count;

    NozzleGroupInfo() = default;

    NozzleGroupInfo(const std::string& nozzle_diameter_, const NozzleVolumeType volume_type_, const int extruder_id_, const int nozzle_count_)
        : diameter(nozzle_diameter_), volume_type(volume_type_), extruder_id(extruder_id_), nozzle_count(nozzle_count_)
    {}

    inline bool operator<(const NozzleGroupInfo &rhs) const
    {
        if (extruder_id != rhs.extruder_id) return extruder_id < rhs.extruder_id;
        if (diameter != rhs.diameter) return diameter < rhs.diameter;
        if (volume_type != rhs.volume_type) return volume_type < rhs.volume_type;
        return nozzle_count < rhs.nozzle_count;
    }

    bool is_same_type(const NozzleGroupInfo &rhs) const
    {
        return diameter == rhs.diameter && volume_type == rhs.volume_type && extruder_id == rhs.extruder_id;
    }

    inline bool operator==(const NozzleGroupInfo &rhs) const
    {
        return diameter == rhs.diameter && volume_type == rhs.volume_type && extruder_id == rhs.extruder_id && nozzle_count == rhs.nozzle_count;
    }

    std::string serialize() const;
    static std::optional<NozzleGroupInfo> deserialize(const std::string& str);
};

// Load/unload time constants used by the filament-change-time model.
// Consumed by simulate_filament_change_time() below and carried by the grouping-context
// substrate (FilamentGroupContext::SpeedInfo).
struct FilamentChangeTimeParams
{
    float selector_load_time{0.0f};
    float selector_unload_time{0.0f};
    float standard_load_time{0.0f};
    float standard_unload_time{0.0f};
};

/**
 * @brief Abstract base for a nozzle-grouping result.
 */
class NozzleGroupResultBase
{
protected:
    bool support_dynamic_nozzle_map{false}; // whether dynamic (selector) mapping is used

public:
    NozzleGroupResultBase(bool support_dynamic_map = false) : support_dynamic_nozzle_map(support_dynamic_map) {}
    virtual ~NozzleGroupResultBase() = default;

    virtual std::optional<NozzleInfo> get_nozzle_from_id(int nozzle_id) const = 0;
    virtual std::optional<NozzleInfo> get_first_nozzle_for_filament(int filament_id) const = 0; // logical nozzle a filament first uses

    virtual std::vector<NozzleInfo> get_nozzles_for_filament(int filament_id) const = 0; // every nozzle a filament may use (across all layers)

    bool is_support_dynamic_nozzle_map() const { return support_dynamic_nozzle_map; }

    virtual int get_extruder_count() const = 0;

    virtual std::vector<NozzleInfo> get_used_nozzles_in_extruder(int extruder_id =-1) const = 0;
    virtual std::vector<int> get_used_extruders() const = 0;
    virtual std::vector<unsigned int> get_used_filaments() const = 0;
};

/**
 * @brief Layer-aware nozzle-grouping result.
 * Used by the back-end slicing code; supports per-layer nozzle mapping.
 */
class LayeredNozzleGroupResult : public NozzleGroupResultBase
{
private:
    std::vector<std::vector<int>>          _layer_filament_nozzle_maps; // per-layer filament -> nozzle map
    std::vector<std::vector<unsigned int>> _layer_filament_sequences;   // per-layer filament print order
    std::vector<int>                       _default_filament_nozzle_map; // global filament -> nozzle map
    std::vector<unsigned int>              _used_filaments;              // all used filament indices
    bool                                   _handle_nozzle_as_extruder{ false };
    std::vector<NozzleInfo>                _nozzle_list;                 // global nozzle list

public:
    LayeredNozzleGroupResult(bool support_dynamic_map = false) : NozzleGroupResultBase(support_dynamic_map) {}

    // No selector: one global filament->nozzle map.
    static std::optional<LayeredNozzleGroupResult> create(
        const std::vector<int>&          filament_nozzle_map,
        const std::vector<NozzleInfo>&   nozzle_list,
        const std::vector<unsigned int>& used_filaments);

    // Selector: built from per-layer maps (each layer may differ).
    static std::optional<LayeredNozzleGroupResult> create(
        const std::vector<std::vector<int>>&          layer_filament_nozzle_maps,
        const std::vector<NozzleInfo>&                nozzle_list,
        const std::vector<unsigned int>&              used_filaments,
        const std::vector<std::vector<unsigned int>>& layer_filament_sequences);

    // Multi-nozzle without selector: resolve each requested logical nozzle to a physical nozzle.
    static std::optional<LayeredNozzleGroupResult> create(
        const std::vector<unsigned int>&                    used_filaments,
        const std::vector<int>&                             filament_map,
        const std::vector<int>&                             filament_volume_map,
        const std::vector<int>&                             filament_nozzle_map,
        const std::vector<std::map<NozzleVolumeType, int>>& nozzle_count,
        float                                               diameter);

    // Single-extruder multi-nozzle printers (H3C): every nozzle is its own extruder, so two filaments
    // share an extruder only when they share a nozzle.
    void set_handle_nozzle_as_extruder(bool value) { _handle_nozzle_as_extruder = value; }
    bool is_handle_nozzle_as_extruder() const { return _handle_nozzle_as_extruder; }
    bool are_filaments_same_extruder(int filament_id1, int filament_id2, int layer_id = -1) const;
    bool are_filaments_same_nozzle(int filament_id1, int filament_id2, int layer_id = -1) const;
    int get_extruder_count() const override;

    std::vector<NozzleInfo> get_used_nozzles_in_extruder(int target_extruder_id = -1) const override;
    std::vector<NozzleInfo> get_used_nozzles_in_extruder(int target_extruder_id, int layer_id) const; // layer_id=-1 uses default map
    std::vector<int> get_used_extruders() const override;
    std::vector<int> get_used_extruders(int layer_id) const; // layer_id=-1 returns global extruders

    std::vector<int> get_extruder_map(bool zero_based = true, int layer_id = -1) const;
    std::vector<int> get_nozzle_map(int layer_id = -1) const;
    std::vector<int> get_volume_map(int layer_id = -1) const;

    std::vector<unsigned int> get_used_filaments() const override { return _used_filaments; }
    std::vector<unsigned int> get_used_filaments(int layer_id) const;

    std::optional<NozzleInfo> get_nozzle_for_filament(int filament_id, int layer_id = -1) const;
    std::vector<NozzleInfo> get_nozzles_for_filament(int filament_id) const override;

    std::optional<NozzleInfo> get_nozzle_from_id(int nozzle_id) const override;
    std::optional<NozzleInfo> get_first_nozzle_for_filament(int filament_id) const override;
    int get_extruder_id(int filament_id, int layer_id = -1) const;
    int get_nozzle_id(int filament_id, int layer_id = -1) const;

    size_t get_layer_count() const { return _layer_filament_nozzle_maps.size(); }
    const std::vector<int>& get_layer_filament_nozzle_map(int layer_id) const;
    const std::vector<std::vector<int>> &get_layer_filament_nozzle_maps() const { return _layer_filament_nozzle_maps; }
    const std::vector<std::vector<unsigned int>>& get_layer_filament_sequences() const { return _layer_filament_sequences; }

    // Estimate the flush weight of a filament-change sequence given the per-extruder flush matrix
    // (extruder -> from-filament -> to-filament).
    int estimate_seq_flush_weight(const std::vector<std::vector<std::vector<float>>>& flush_matrix, const std::vector<int>& filament_change_seq) const;
};

/**
 * @brief Layer-less nozzle-grouping result for the device side (static nozzle mapping only).
 * Reconstructed from a loaded gcode.3mf together with the filament/nozzle change sequences.
 */
class StaticNozzleGroupResult : public NozzleGroupResultBase
{
private:
    std::map<int, std::set<int>> _filament_to_nozzles; // every nozzle a filament may map to
    std::map<int, NozzleInfo>    _nozzle_list_map;      // used nozzles, keyed by logical nozzle id
    std::vector<int>             _filament_change_seq;  // filament sequence used to resolve first-use
    std::vector<int>             _nozzle_change_seq;    // logical-nozzle sequence paired with the filament sequence

public:
    StaticNozzleGroupResult(bool support_dynamic_map) : NozzleGroupResultBase(support_dynamic_map) {}
    // Build from a loaded 3mf, with the filament/nozzle change sequences.
    static std::optional<StaticNozzleGroupResult> create(
        const std::vector<FilamentInfo>& filaments_info,
        const std::vector<NozzleInfo>&   nozzles_info,
        const std::vector<int>&          filament_change_seq,
        const std::vector<int>&          nozzle_change_seq,
        bool support_dynamic_map);

    int get_extruder_count() const override;
    std::vector<NozzleInfo> get_used_nozzles_in_extruder(int extruder_id = -1) const override;
    std::vector<int> get_used_extruders() const override;
    std::vector<unsigned int> get_used_filaments() const override;

    std::optional<NozzleInfo> get_nozzle_from_id(int nozzle_id) const override;

    std::vector<NozzleInfo> get_nozzles_for_filament(int filament_id) const override;
    std::optional<NozzleInfo> get_first_nozzle_for_filament(int filament_id) const override;
};

// Tracks, during the filament-change simulation, which filament sits in each physical nozzle
// and which nozzle each extruder currently carries.
class NozzleStatusRecorder
{
private:
    std::unordered_map<int, int> nozzle_filament_status; // Track filament in each nozzle
    std::unordered_map<int, int> extruder_nozzle_status; // Track nozzle for each extruder
    int current_extruder_id_ = -1;                       // Track current extruder id

public:
    NozzleStatusRecorder() = default;
    bool is_nozzle_empty(int nozzle_id) const;
    int  get_filament_in_nozzle(int nozzle_id) const;
    int  get_nozzle_in_extruder(int extruder_id) const;
    int  get_current_extruder_id() const { return current_extruder_id_; }

    void clear_nozzle_status(int nozzle_id);
    void set_current_extruder_id(int extruder_id) { current_extruder_id_ = extruder_id; }

    // Update the status of a nozzle with new filament and extruder information
    void set_nozzle_status(int nozzle_id, int filament_id, int extruder_id = -1);

    // key: nozzle id, value: filament id (-1 = the nozzle carries no filament)
    const std::unordered_map<int, int>& get_nozzle_filament_map() const { return nozzle_filament_status; }
    // key: extruder id, value: nozzle id (-1 = the extruder carries no nozzle)
    const std::unordered_map<int, int>& get_extruder_nozzle_map() const { return extruder_nozzle_status; }
};

struct FilamentChangeSimResult {
    double actual_time = 0.0;
    double sliced_time = 0.0;
};

// Analytic filament-change-time model. Given the used filaments, the nozzle
// list, the filament/nozzle change sequences, each filament's AMS group and the load/unload time
// constants, it simulates AMS->selector->extruder transport (with optional AMS pre-load overlap)
// and returns the actual print time plus the slicer-estimated time. Self-contained: it never
// touches the g-code time estimator.
FilamentChangeSimResult simulate_filament_change_time(
    const std::vector<int>&           logical_filaments,
    const std::vector<NozzleInfo>&    nozzle_list,
    const std::vector<int>&           filament_change_seq,
    const std::vector<int>&           nozzle_change_seq,
    const std::vector<int>&           group_of_filament,
    const FilamentChangeTimeParams&   time_params,
    const std::vector<bool>&          ams_preload_enabled = {},
    bool                              calc_sliced_time = false);

// ==================== tool functions ====================
// Make each filament's per-layer nozzle assignment gap-free: layers where a filament is not
// extruded inherit the nozzle it last used (forward carry); layers before its first use inherit
// the first nozzle it ever uses (back-fill). Entries on layers where the filament is actually
// used stay untouched. Needed for stitched sequential maps, where consumers indexing with an
// object-local layer id must resolve the same nozzle as global-id consumers except across a
// genuine mid-print reassignment.
void normalize_nozzle_map_per_layer(std::vector<std::vector<int>>&                layer_filament_nozzle_maps,
                                    const std::vector<std::vector<unsigned int>>& layer_filaments);
std::vector<NozzleInfo> build_nozzle_list(std::vector<NozzleGroupInfo> info);
// Lists a topology's nozzles in topology order up to each tool's last installed one, so group_id is the index and
// extruder_id the tool, with installed false for an empty position.
std::vector<NozzleInfo> build_nozzle_list(const MachineTopology &topology);
// The nozzle list of build_nozzle_list(topology) with the nozzles the grouping can't use marked not installed. With
// multi nozzle diameter mode off the slice is for each extruder's nozzle_diameter, so a nozzle of another diameter
// can't print it.
std::vector<NozzleInfo> build_usable_nozzle_list(const MachineTopology &topology, const std::vector<double> &extruder_diameters,
                                                 bool multi_diameter_mode);
// The flow type each filament has to print on, nvtHybrid where any will do. Only the manual mode pins filaments, and
// only with a filament_volume_map of one entry per filament; otherwise the map may be stale and is not used.
std::vector<int> grouping_filament_volume_map(FilamentMapMode mode, const std::vector<int> &filament_volume_map, size_t filament_count);
// The nozzle sizes the given filaments (0-based) were set to that no installed nozzle of the topology has, smallest
// first.
std::vector<double> missing_rack_nozzle_diameters(const MachineTopology &topology, const PrintConfig &print_config, const std::vector<unsigned int> &filament_ids);
// Hotend racks: how many filaments each hotend of a nozzle list built from the topology can hold in one print, one
// entry per list entry. A hotend holds one filament for every lane that feeds it (an AMS on that hotend, the lanes in
// lane_feeds or the lanes a printer reports), and at least one; an empty position holds none.
std::vector<int> rack_hotend_capacities(const MachineTopology &topology, const std::vector<NozzleInfo> &nozzle_list);
// The address (the topology's addr_id) of each entry of a nozzle list built from the topology, -1 for an entry the
// topology has no nozzle for, such as a virtual hotend.
std::vector<int> nozzle_addr_ids(const MachineTopology &topology, const std::vector<NozzleInfo> &nozzle_list);
// Hotend racks: the loaded filaments a printer reports by hotend address (nozzle_id is the addr_id on the rack's one
// toolhead), with nozzle_id turned into the group_id of that hotend in nozzle_list. A filament reported at an address
// the list has no hotend for is left out.
std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> rack_loaded_filaments_by_group(
    const MachineTopology &topology, const std::vector<NozzleInfo> &nozzle_list,
    const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> &loaded_by_addr);
// Hotend racks: raises each hotend's capacity to its own lane plus each tray the printer reports in a unit bound to it
// alone, which the topology doesn't know. loaded_by_group comes from rack_loaded_filaments_by_group().
void add_reported_rack_places(std::vector<int> &capacities, const std::vector<NozzleInfo> &nozzle_list,
                              const std::vector<FilamentGroupUtils::NozzleLoadedFilamentInfo> &loaded_by_group);
// Marks the nozzles whose size is not their tool's own (tool_diameters, by tool) as not installed, for a print that uses
// one nozzle size.
void leave_out_other_sizes(std::vector<NozzleInfo> &nozzle_list, const std::vector<double> &tool_diameters);
// Hotend racks: the hotend of each filament in a custom map, as its index in nozzle_list. prints holds the filaments of
// each print the map is for, and a hotend's capacity counts for each print on its own. A filament keeps its hotend in
// nozzle_map while that one suits it and has room, or without asking for room when keep_full is set. The others then take
// the first hotend with room that they can print with, else the first they can print with, else the first installed one.
// The filaments of prints choose first; the rest get a hotend too, so that no entry is left on one the rack doesn't have.
// nozzle_map is returned as it is when no hotend is installed. filament_diameters is the nozzle size each filament is
// sliced for, in the format of NozzleInfo::diameter; a filament it has no size for can print from any.
std::vector<int> place_filaments_on_rack(const std::vector<NozzleInfo> &nozzle_list, const std::vector<int> &capacities,
                                         const std::vector<int> &nozzle_map, const std::vector<std::vector<unsigned int>> &prints,
                                         const std::map<int, std::set<NozzleVolumeType>> &unprintable_flow, bool keep_full = false,
                                         const std::vector<std::string> &filament_diameters = {});

// Why a custom rack map cannot be printed.
struct RackMapProblem
{
    enum class Kind
    {
        NoHotend,   // the rack has no hotend the print can use
        NoSettings, // the filament has no settings for the hotend's flow type, or its hotend is not installed
        WrongSize,  // the filament is sliced for another nozzle size than the hotend's
        NoRoom      // the hotend gets more filaments in one print than it can hold
    };
    Kind kind     = Kind::NoHotend;
    int  hotend   = -1; // index in the nozzle list
    int  filament = -1; // 0-based, for NoSettings and WrongSize
};
// Hotend racks: the first problem of nozzle_map in any of prints, none when they can all be printed. Pass
// one_lane_per_hotend false for a rack whose hotends share a path (MachineTopology::feeds_each_nozzle()): such a hotend
// can change its filament, so there is no limit on how many it prints.
std::optional<RackMapProblem> check_rack_map(const std::vector<NozzleInfo> &nozzle_list, const std::vector<int> &capacities,
                                             bool one_lane_per_hotend, const std::vector<int> &nozzle_map,
                                             const std::vector<std::vector<unsigned int>> &prints,
                                             const std::map<int, std::set<NozzleVolumeType>> &unprintable_flow,
                                             const std::vector<std::string> &filament_diameters = {});
// Hotend racks: adds virtual hotends (copies of a real hotend of the size a filament needs, Standard ones of
// default_diameter for filaments with no size) to nozzle_list until the used filaments fit, and returns each
// hotend's capacity by group_id. A virtual hotend holds one filament. selected_nozzle_diameters is indexed by
// filament, in the format of NozzleInfo::diameter. Ported from Bambu Studio.
std::vector<int> add_virtual_rack_hotends(const MachineTopology            &topology,
                                          std::vector<NozzleInfo>          &nozzle_list,
                                          const std::vector<unsigned int>  &used_filaments,
                                          const std::vector<std::string>   &selected_nozzle_diameters,
                                          const std::string                &default_diameter);
// The filament_diameter_map entries in the format of NozzleInfo::diameter (format_diameter_to_str), so the
// grouping can compare them with the nozzle list: the filament list and the printer sync store "0.60",
// the nozzle list holds "0.6". Empty entries (no size chosen) and multi-size entries ("0.4;0.6") stay as is.
std::vector<std::string> nozzle_diameter_keys_for_filaments(const std::vector<std::string> &filament_diameter_map);
// One hotend a rack printer reports, as the rack sync places it.
struct ReportedRackHotend
{
    bool               on_toolhead = false; // the hotend mounted on the toolhead
    int                nozzle_id   = -1;    // the printer's id, the rack position of a hotend in the rack
    std::optional<int> addr_id;             // the address the printer reports, if it reports one
};
// The rack position of each reported hotend in a rack of `slot_count` positions: for each position,
// the index into `hotends` of the hotend there, or -1 when it is empty. A hotend sits at the address
// the printer reports. Without one, a hotend in the rack sits at its id and the toolhead's hotend
// takes the first vacant position. The toolhead's hotend wins a position a rack hotend also claims.
// Same placement as Bambu Studio's placed_nozzles().
std::vector<int> place_rack_hotends(const std::vector<ReportedRackHotend> &hotends, int slot_count);
// Whether the printer reports the hotend with this id as present: bit `id` of the "exist" mask in the
// printer's nozzle report, as Bambu Studio reads it for DevNozzle::IsExist(). A hotend pulled from
// its dock stays in the report with its bit cleared. Ids the mask cannot hold count as present.
bool reported_hotend_present(uint64_t exist_bits, int id);
std::vector<NozzleInfo> build_nozzle_list(double diameter, const std::vector<int>& filament_nozzle_map,
                                          const std::vector<int>& filament_volume_map, const std::vector<int>& filament_map);
// Load nozzle infos from a gcode.3mf, handling backward compatibility with older 3mf that did not
// record standalone <nozzle> tags: falls back to the per-filament group_id/diameter/volume_type, and
// (for the oldest single-nozzle 3mf) to the filament_map + extruder volume types + nozzle diameters.
std::vector<NozzleInfo> load_nozzle_infos_with_compatibility(
    const std::vector<NozzleInfo>& nozzle_infos,
    const std::vector<FilamentInfo>& filament_infos,
    const std::vector<int>& filament_map,
    const std::vector<NozzleVolumeType>& extruder_volume_types,
    const std::vector<double>& nozzle_diameter
);
} // namespace MultiNozzleUtils
} // namespace Slic3r

#endif // MULTI_NOZZLE_UTILS_HPP
