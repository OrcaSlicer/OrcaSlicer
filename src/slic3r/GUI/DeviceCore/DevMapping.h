#pragma once

#include <optional>
#include <vector>
#include <wx/string.h>

namespace Slic3r { struct FilamentInfo; }

namespace Slic3r
{
//Previous definitions
class MachineObject;

enum MappingOption
{
    USE_LEFT_AMS = 0,
    USE_RIGHT_AMS,
    USE_LEFT_EXT,
    USE_RIGHT_EXT
};

class DevMappingUtil
{
public:
    DevMappingUtil() = delete;
    ~DevMappingUtil() = delete;

public:
    static bool is_valid_mapping_result(const MachineObject* obj, std::vector<FilamentInfo>& result, bool check_empty_slot = false);

    // Whether a hotend prints from both an external spool and an AMS slot in this mapping. On a direct-connected
    // rack each slot feeds one rack position, so this is per hotend there (3-Ext and AMS slot 3 share hotend 3,
    // 1-Ext and slot 3 don't); elsewhere it is per extruder, as before.
    static bool has_ext_and_ams_on_one_hotend(MachineObject* obj, const std::vector<FilamentInfo>& mapping);

    // `only_extruder_id` restricts the candidates to the AMS units bound to that
    // extruder and that extruder's own external spool, so a caller can map one extruder at a time.
    // It takes precedence over the left/right flags of `map_opt`.
    // Returns -1 when `filaments` is empty; otherwise 0 once a mapping has been attempted, even if
    // the result is incomplete or invalid (callers validate it separately).
    static int ams_filament_mapping(const MachineObject* obj, const std::vector<FilamentInfo>& filaments, std::vector<FilamentInfo>& result, std::vector<bool> map_opt, std::vector<int> exclude_id = std::vector<int>(), bool nozzle_has_ams_then_ignore_ext = false, std::optional<int> only_extruder_id = std::nullopt);
};

};