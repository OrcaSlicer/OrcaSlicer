#ifndef FILAMENT_GROUP_UTILS_HPP
#define FILAMENT_GROUP_UTILS_HPP

#include <cstddef>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>
#include <map>
#include <string>
#include <exception>

#include "PrintConfig.hpp"
#include "MultiNozzleUtils.hpp"
#include "MachineTopology.hpp"

namespace Slic3r
{
    namespace FilamentGroupUtils
    {
        struct Color
        {
            unsigned char r = 0;
            unsigned char g = 0;
            unsigned char b = 0;
            unsigned char a = 255;
            Color(unsigned char r_ = 0, unsigned char g_ = 0, unsigned char b_ = 0, unsigned a_ = 255) :r(r_), g(g_), b(b_), a(a_) {}
            Color(const std::string& hexstr);
            bool operator<(const Color& other) const;
            bool operator==(const Color& other) const;
            bool operator!=(const Color& other) const;
            std::string to_hex_str(bool include_alpha = false) const;
        };


        struct FilamentInfo {
            Color color;
            std::string type;
            bool is_support;
            // How this filament is used across the model. Orca's shipping grouping
            // algorithm does not read it yet; defaulted so a default-built FilamentInfo
            // is deterministic. The nozzle-centric engine consumes it later.
            FilamentUsageType usage_type = FilamentUsageType::ModelOnly;
            // Filament diameter in mm; 0 means unknown. Keeps 2.85mm filament on the dedicated
            // TPU285 hotend and 1.75mm filament off it (H3C), even for custom filaments whose
            // variant list is incomplete.
            float diameter{0.f};
        };

        // Only a TPU285 hotend takes 2.85 mm filament. Unknown diameters impose no restriction.
        inline bool filament_diameter_matches_nozzle_volume(float diameter, NozzleVolumeType volume_type)
        {
            return diameter <= 0.f || (diameter > 2.5f) == (volume_type == nvtTPU285);
        }

        // Auto can replace the previous flow assignments unless each filament has an explicit nozzle size and flow.
        // A stale map from another filament list does not specify pins.
        inline bool uses_filament_volume_map(const PrintConfig &config, FilamentMapMode mode)
        {
            return (mode == fmmManual || mode == fmmNozzleManual || config.multi_nozzle_diameter_mode.value) &&
                   config.filament_volume_map.size() == config.filament_colour.size();
        }

        struct MachineFilamentInfo: public FilamentInfo {
            int extruder_id;
            bool is_extended;
            // The slot's filament preset id (tray_info_idx), which tells apart sub-types of one
            // filament_type, e.g. GFA17 (PLA Translucent) and GFL99 (Generic PLA).
            std::string filament_id;
            // Ignores filament_id, so slots of the same type and colour but different sub-types are
            // interchangeable candidates for one filament.
            bool operator<(const MachineFilamentInfo& other) const;
        };

        // A filament the printer reports ready at one hotend of a nozzle rack: loaded in the hotend, on a lane or
        // external spool that feeds it, or in a unit bound to it. nozzle_id is the hotend's address on the rack's
        // tool (the topology's addr_id); the grouping looks the hotend up by it. The Auto For Match mode prints each
        // filament on the hotend whose loaded filament matches it. Ported from Bambu Studio; any printer that reports
        // what each hotend holds can fill it.
        struct NozzleLoadedFilamentInfo : public FilamentInfo
        {
            int         nozzle_id = -1;
            std::string filament_id;
            bool        valid = false;
            // Whether the filament takes a place of its own on the hotend, as each tray of a unit bound to that hotend
            // alone does. The filament in the hotend, its lane and its external spool share the hotend's one place.
            bool        own_place = false;

            bool operator==(const NozzleLoadedFilamentInfo& other) const
            {
                return nozzle_id == other.nozzle_id &&
                    filament_id == other.filament_id &&
                    valid == other.valid &&
                    own_place == other.own_place &&
                    color == other.color &&
                    type == other.type &&
                    is_support == other.is_support &&
                    usage_type == other.usage_type &&
                    diameter == other.diameter;
            }
        };


        class FilamentGroupException: public std::exception {
        public:
            enum ErrorCode {
                EmptyAmsFilaments,
                ConflictLimits,
                Unknown
            };

        private:
            ErrorCode code_;
            std::string message_;

        public:
            FilamentGroupException(ErrorCode code, const std::string& message)
                : code_(code), message_(message) {}

            ErrorCode code() const noexcept {
                return code_;
            }

            const char* what() const noexcept override {
                return message_.c_str();
            }
        };


        // How many filaments each tool holds by the rule of Bambu's two-extruder printers, one entry per tool and at
        // least two. A tool holds the lanes that feed it alone, or one for its external spool when there are none, and
        // every filament while the filament switcher is on.
        std::vector<int> bambu_tool_capacities(const MachineTopology& topology, bool has_filament_switcher, int filament_count);

        // How many filaments each tool holds on a printer that reports its capabilities, one entry per tool and at
        // least two. A tool holds the lanes that reach it and its external spool, which OPCP lists on every tool.
        std::vector<int> reported_tool_capacities(const MachineTopology& topology);

        // One list per extruder, at least two.
        std::vector<std::vector<MachineFilamentInfo>> build_machine_filaments(const std::vector<std::vector<DynamicPrintConfig>>& filament_configs, size_t extruder_count, bool ignore_ext_filament);

        // Per-extruder projection of an AMS inventory payload: only the keys the grouping consumes
        // (colour, type, tray_name, filament_is_support, filament_id); slots lacking colour, type or
        // tray_name are dropped.
        std::vector<std::vector<MachineFilamentInfo>> build_full_machine_filaments(const std::vector<std::vector<DynamicPrintConfig>>& filament_configs);

        // Compares two AMS inventory payloads by that projection, so volatile keys (remaining amount,
        // temperatures, filament_changed) never count as a change. A payload carrying no tray configs at
        // all is "unknown" (AMS not connected) and reports no change.
        bool machine_filaments_changed(const std::vector<std::vector<DynamicPrintConfig>>& old_configs,
                                       const std::vector<std::vector<DynamicPrintConfig>>& new_configs);

        // Merges the unprintable filaments into one set per extruder, at least two, and returns false when it
        // drops a limit that would leave a filament no extruder.
        bool collect_unprintable_limits(const std::vector<std::set<int>>& physical_unprintables, const std::vector<std::set<int>>& geometric_unprintables, size_t extruder_count, std::vector<std::set<int>>& unprintable_limits);

        // Removes the items that are in every set and returns whether there were any.
        bool remove_shared(std::vector<std::set<int>>& sets);

        void extract_indices(const std::vector<unsigned int>& used_filaments, const std::vector<std::set<int>>& unprintable_elems, std::vector<std::set<int>>& unprintable_idxs);

        void extract_unprintable_limit_indices(const std::vector<std::set<int>>& unprintable_elems, const std::vector<unsigned int>& used_filaments, std::map<int, int>& unplaceable_limits);

        void extract_unprintable_limit_indices(const std::vector<std::set<int>>& unprintable_elems, const std::vector<unsigned int>& used_filaments, std::unordered_map<int, std::vector<int>>& unplaceable_limits);

        bool check_printable(const std::vector<std::set<int>>& groups, const std::map<int, int>& unprintable);

        // Nozzle-centric grouping helpers. The estimate helpers read a LayeredNozzleGroupResult's
        // per-layer extruder/nozzle usage; the two builders support building the grouping context
        // (extruder->nozzle inventory) and writing back a resolved map onto only the used-filament
        // slots.
        int get_estimate_extruder_change_count(const std::vector<std::vector<unsigned int>>& layer_filaments, const MultiNozzleUtils::LayeredNozzleGroupResult& extruder_nozzle_info);

        int get_estimate_nozzle_change_count(const std::vector<std::vector<unsigned int>>& layer_filaments, const MultiNozzleUtils::LayeredNozzleGroupResult& extruder_nozzle_info);

        std::pair<int, int> get_estimate_extruder_filament_change_count(const MultiNozzleUtils::LayeredNozzleGroupResult& extruder_nozzle_info);

        std::map<int, std::vector<int>> build_extruder_nozzle_list(const std::vector<MultiNozzleUtils::NozzleInfo>& nozzle_list);

        std::vector<int> update_used_filament_values(const std::vector<int>& old_values, const std::vector<int>& new_values, const std::vector<unsigned int>& used_filaments);
    }


}


#endif
