#include "FilamentGroupUtils.hpp"
#include <cassert>
#include <ios>
#include <iomanip>
#include <map>
#include <cstddef>
#include "PrintConfig.hpp"
#include "Config.hpp"
#include <algorithm>
#include "libslic3r.h"
#include "MultiNozzleUtils.hpp"
#include "MachineTopology.hpp"
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <utility>
#include <unordered_map>

namespace Slic3r
{
namespace FilamentGroupUtils
{
    Color::Color(const std::string& hexstr) {
        if (hexstr.empty() || (hexstr.length() != 9 && hexstr.length() != 7) || hexstr[0] != '#')
        {
            assert(false);
            r = 0, g = 0, b = 0, a = 255;
            return;
        }

        auto hexToByte = [](const std::string& hex)->unsigned char
            {
                unsigned int byte;
                std::istringstream(hex) >> std::hex >> byte;
                return static_cast<unsigned char>(byte);
            };
        r = hexToByte(hexstr.substr(1, 2));
        g = hexToByte(hexstr.substr(3, 2));
        b = hexToByte(hexstr.substr(5, 2));
        if (hexstr.size() == 9)
            a = hexToByte(hexstr.substr(7, 2));
    }

    bool Color::operator<(const Color& other) const
    {
        if (r != other.r) return r < other.r;
        if (g != other.g) return g < other.g;
        if (b != other.b) return b < other.b;
        return a < other.a;
    }

    bool Color::operator==(const Color& other) const
    {
        return r == other.r && g == other.g && b == other.b && a == other.a;

    }

    bool Color::operator!=(const Color& other) const
    {
        return r != other.r || g != other.g || b != other.b || a != other.a;
    }

    std::string Color::to_hex_str(bool include_alpha) const {
        std::ostringstream oss;
        oss << "#" << std::hex << std::setfill('0')
            << std::setw(2) << static_cast<int>(r)
            << std::setw(2) << static_cast<int>(g)
            << std::setw(2) << static_cast<int>(b);

        if (include_alpha) {
            oss << std::setw(2) << static_cast<int>(a);
        }
        return oss.str();
    }


    bool MachineFilamentInfo::operator<(const MachineFilamentInfo& other) const
    {
        if (color != other.color) return color < other.color;
        if (type != other.type) return type < other.type;
        return is_support <other.is_support;
    }


    std::vector<int> bambu_tool_capacities(const MachineTopology& topology, bool has_filament_switcher, int filament_count)
    {
        std::vector<int> capacities(std::max<size_t>(topology.tools.size(), 2), 1);
        for (size_t idx = 0; idx < topology.tools.size(); ++idx)
            capacities[idx] = std::max(topology.own_lanes(int(idx)), 1);
        if (has_filament_switcher)
            for (int& capacity : capacities)
                capacity = std::max(capacity, filament_count);
        return capacities;
    }

    std::vector<int> reported_tool_capacities(const MachineTopology& topology)
    {
        std::vector<int> capacities(std::max<size_t>(topology.tools.size(), 2), 1);
        for (size_t idx = 0; idx < topology.tools.size(); ++idx)
            capacities[idx] = topology.lanes_reaching(int(idx)) + 1;
        return capacities;
    }

    std::vector<int> nozzle_capacities(const MachineTopology& topology, const std::vector<int>& tool_capacities)
    {
        const auto& nozzles = topology.nozzles;
        if (std::none_of(nozzles.begin(), nozzles.end(), [](const MachineTopology::Nozzle& nozzle) { return nozzle.own_path; }))
            return {};
        std::vector<int> capacities;
        for (size_t idx = 0; idx < nozzles.size(); ++idx) {
            const int tool = nozzles[idx].tool;
            if (tool >= 0 && tool < int(topology.tools.size()) && topology.tools[tool].fed_nozzle == int(idx))
                capacities.push_back(topology.lanes_reaching(tool) + 1);
            else if (nozzles[idx].own_path)
                capacities.push_back(1);
            else
                capacities.push_back(tool >= 0 && tool < int(tool_capacities.size()) ? tool_capacities[tool] : 1);
        }
        return capacities;
    }

    std::vector<std::vector<MachineFilamentInfo>> build_full_machine_filaments(const std::vector<std::vector<DynamicPrintConfig>>& filament_configs)
    {
        auto extract_filament_type = [](const std::string& s)->std::string {
            static const std::regex r1(R"(^Sup.(\w+)$)");
            static const std::regex r2(R"(^(\w+)-S$)");

            std::smatch m;
            if (std::regex_match(s, m, r1))
                return m[1].str();
            if (std::regex_match(s, m, r2))
                return m[1].str();
            return s;
            };

        // change filament type to type format in preset
        // One bucket per extruder, at least two, never fewer than the payload so the loop below
        // cannot index out of bounds.
        std::vector<std::vector<MachineFilamentInfo>> machine_filaments(std::max<size_t>(filament_configs.size(), 2));
        for (size_t idx = 0; idx < filament_configs.size(); ++idx) {
            auto& arr = filament_configs[idx];
            for (auto& item : arr) {
                MachineFilamentInfo temp;
                std::string type;
                std::string color;
                std::string tray_name;
                bool is_support_filament = false;

                if (auto color_ptr = item.option<ConfigOptionStrings>("filament_colour"); color_ptr && !color_ptr->values.empty())
                    color = color_ptr->get_at(0);
                if (auto type_ptr = item.option<ConfigOptionStrings>("filament_type"); type_ptr && !type_ptr->values.empty()) {
                    type = type_ptr->get_at(0);
                    type = extract_filament_type(type);
                }
                if (auto tray_ptr = item.option<ConfigOptionStrings>("tray_name"); tray_ptr && !tray_ptr->values.empty())
                    tray_name = tray_ptr->get_at(0);
                if (auto support_ptr = item.option<ConfigOptionBools>("filament_is_support"); support_ptr && !support_ptr->values.empty())
                    is_support_filament = support_ptr->get_at(0);
                if (auto id_ptr = item.option<ConfigOptionStrings>("filament_id"); id_ptr && !id_ptr->values.empty())
                    temp.filament_id = id_ptr->get_at(0);

                if (color.empty() || type.empty() || tray_name.empty())
                    continue;

                temp.color = Color(color);
                temp.type =type;
                temp.extruder_id = idx;
                temp.is_extended = tray_name == "Ext"; // hard-coded ext flag
                temp.is_support = is_support_filament;
                machine_filaments[idx].emplace_back(std::move(temp));
            }
        }
        return machine_filaments;
    }

    bool machine_filaments_changed(const std::vector<std::vector<DynamicPrintConfig>>& old_configs,
                                   const std::vector<std::vector<DynamicPrintConfig>>& new_configs)
    {
        // A payload carrying no tray configs at all means "inventory not known yet" (AMS not
        // connected), not "the AMS has no filaments": a connected device reports one config per slot,
        // so clearing the last spool still has to count as a change.
        const auto has_any_tray = [](const std::vector<std::vector<DynamicPrintConfig>>& payload) {
            for (const std::vector<DynamicPrintConfig>& extruder : payload)
                if (!extruder.empty())
                    return true;
            return false;
        };
        const std::vector<std::vector<MachineFilamentInfo>> old_projected = build_full_machine_filaments(old_configs);
        const std::vector<std::vector<MachineFilamentInfo>> new_projected = build_full_machine_filaments(new_configs);
        if (!has_any_tray(old_configs) || !has_any_tray(new_configs))
            return false;
        if (old_projected.size() != new_projected.size())
            return true;
        for (size_t idx = 0; idx < old_projected.size(); ++idx) {
            const std::vector<MachineFilamentInfo>& old_slots = old_projected[idx];
            const std::vector<MachineFilamentInfo>& new_slots = new_projected[idx];
            // Slot order is significant: build_machine_filaments() groups by slot position.
            if (old_slots.size() != new_slots.size())
                return true;
            for (size_t i = 0; i < old_slots.size(); ++i) {
                const MachineFilamentInfo& a = old_slots[i];
                const MachineFilamentInfo& b = new_slots[i];
                const bool slot_changed = a.color != b.color || a.type != b.type || a.is_support != b.is_support
                                       || a.is_extended != b.is_extended || a.filament_id != b.filament_id;
                if (slot_changed)
                    return true;
            }
        }
        return false;
    }

    std::vector<std::vector<MachineFilamentInfo>> build_machine_filaments(const std::vector<std::vector<DynamicPrintConfig>>& filament_configs, size_t extruder_count, bool ignore_ext_filament)
    {
        std::vector<std::vector<MachineFilamentInfo>> ret(std::max<size_t>(extruder_count, 2));
        std::vector<std::vector<MachineFilamentInfo>> full_machine_filaments = build_full_machine_filaments(filament_configs);
        for (size_t idx = 0; idx < std::min(ret.size(), full_machine_filaments.size()); ++idx) {
            std::vector<MachineFilamentInfo> tmp;
            for (size_t j = 0; j < full_machine_filaments[idx].size(); ++j) {
                auto& machine_filament = full_machine_filaments[idx][j];
                if (!machine_filament.is_extended)
                    tmp.emplace_back(machine_filament);
            }

            // if do not have valid ams filament, try to use ext filament
            if (tmp.empty() && !ignore_ext_filament) {
                for (size_t j = 0; j < full_machine_filaments[idx].size(); ++j) {
                    auto& machine_filament = full_machine_filaments[idx][j];
                    if (machine_filament.is_extended)
                        tmp.emplace_back(machine_filament);
                }
            }

            ret[idx] = std::move(tmp);
        }
        return ret;
    }

    bool collect_unprintable_limits(const std::vector<std::set<int>>& physical_unprintables, const std::vector<std::set<int>>& geometric_unprintables, size_t extruder_count, std::vector<std::set<int>>& unprintable_limits)
    {
        const size_t size = std::max<size_t>(extruder_count, 2);
        unprintable_limits.clear();
        unprintable_limits.resize(size);
        auto resized_physical_unprintables = physical_unprintables;
        resized_physical_unprintables.resize(size);
        auto resized_geometric_unprintables = geometric_unprintables;
        resized_geometric_unprintables.resize(size);

        bool conflict = false;
        conflict |= remove_shared(resized_physical_unprintables);
        conflict |= remove_shared(resized_geometric_unprintables);

        // Physical limits merge first, so they win a conflict.
        std::map<int, std::set<int>> filament_unprintable_exts;
        for (auto& ext_unprintables : { resized_physical_unprintables,resized_geometric_unprintables }) {
            std::map<int, std::set<int>> source_exts;
            for (int eid = 0; eid < (int)ext_unprintables.size(); ++eid)
                for (int fid : ext_unprintables[eid])
                    source_exts[fid].insert(eid);
            for (auto& [fid, eids] : source_exts) {
                std::set<int> merged = filament_unprintable_exts[fid];
                merged.insert(eids.begin(), eids.end());
                if (merged.size() == size)
                    conflict = true;
                else
                    filament_unprintable_exts[fid] = std::move(merged);
            }
        }
        for (auto& [fid, eids] : filament_unprintable_exts)
            for (int eid : eids)
                unprintable_limits[eid].insert(fid);

        return !conflict;
    }

    bool remove_shared(std::vector<std::set<int>>& sets)
    {
        if (sets.size() < 2)
            return false;
        std::vector<int> shared;
        for (int item : sets.front())
            if (std::all_of(sets.begin() + 1, sets.end(), [item](const std::set<int>& s) { return s.count(item) > 0; }))
                shared.emplace_back(item);
        for (auto& s : sets)
            for (int item : shared)
                s.erase(item);
        return !shared.empty();
    }

    void extract_indices(const std::vector<unsigned int>& used_filaments, const std::vector<std::set<int>>& unprintable_elems, std::vector<std::set<int>>& unprintable_idxs)
    {
        std::vector<std::set<int>>(unprintable_elems.size()).swap(unprintable_idxs);
        for (size_t gid = 0; gid < unprintable_elems.size(); ++gid) {
            for (auto& f : unprintable_elems[gid]) {
                auto iter = std::find(used_filaments.begin(), used_filaments.end(), (unsigned)f);
                if (iter != used_filaments.end())
                    unprintable_idxs[gid].insert(iter - used_filaments.begin());
            }
        }
    }

    void extract_unprintable_limit_indices(const std::vector<std::set<int>>& unprintable_elems, const std::vector<unsigned int>& used_filaments, std::map<int, int>& unplaceable_limits)
    {
        unplaceable_limits.clear();
        // map the unprintable filaments to idx of used filaments , if not used ,just ignore
        std::vector<std::set<int>> unprintable_idxs;
        extract_indices(used_filaments, unprintable_elems, unprintable_idxs);
        remove_shared(unprintable_idxs);

        for (size_t idx = 0; idx < unprintable_idxs.size(); ++idx) {
            for (auto f : unprintable_idxs[idx])
                if (unplaceable_limits.count(f) == 0)
                    unplaceable_limits[f] = idx;
        }
    }


    void extract_unprintable_limit_indices(const std::vector<std::set<int>>& unprintable_elems, const std::vector<unsigned int>& used_filaments, std::unordered_map<int, std::vector<int>>& unplaceable_limits)
    {
        unplaceable_limits.clear();
        std::vector<std::set<int>>unprintable_idxs;
        // map the unprintable filaments to idx of used filaments , if not used ,just ignore
        extract_indices(used_filaments, unprintable_elems, unprintable_idxs);
        // remove elems that no extruder can print
        remove_shared(unprintable_idxs);

        for (size_t group_id = 0; group_id < unprintable_idxs.size(); ++group_id)
            for (auto f : unprintable_idxs[group_id])
                unplaceable_limits[f].emplace_back(group_id);

        for (auto& elem : unplaceable_limits)
            sort_remove_duplicates(elem.second);
    }

    bool check_printable(const std::vector<std::set<int>>& groups, const std::map<int,int>& unprintable)
    {
        for (size_t i = 0; i < groups.size(); ++i) {
            auto& group = groups[i];
            for (auto& filament : group) {
                if (auto iter = unprintable.find(filament); iter != unprintable.end() && i == iter->second)
                    return false;
            }
        }
        return true;
    }

    int get_estimate_extruder_change_count(const std::vector<std::vector<unsigned int>> &layer_filaments, const MultiNozzleUtils::LayeredNozzleGroupResult &extruder_nozzle_info)
    {
        int ret = 0;
        for (size_t layer_id = 0; layer_id < layer_filaments.size(); ++layer_id) {
            int extruder_count = extruder_nozzle_info.get_used_extruders(layer_id).size();
            ret += (extruder_count - 1);
        }
        return ret;
    }

    int get_estimate_nozzle_change_count(const std::vector<std::vector<unsigned int>> &layer_filaments, const MultiNozzleUtils::LayeredNozzleGroupResult &extruder_nozzle_info)
    {
        int ret = 0;
        for (size_t layer_id = 0; layer_id < layer_filaments.size(); ++layer_id) {
            auto  extruder_list = extruder_nozzle_info.get_used_extruders(layer_id);
            for (auto extruder_id : extruder_list) {
                int nozzle_count = extruder_nozzle_info.get_used_nozzles_in_extruder(extruder_id, layer_id).size();
                if (nozzle_count > 1) ret += (nozzle_count - 1);
            }
        }
        return ret;
    }

    std::pair<int, int> get_estimate_extruder_filament_change_count(const MultiNozzleUtils::LayeredNozzleGroupResult &extruder_nozzle_info)
    {
        std::pair<int, int> ret{0,0};
        int                 layer_nums = extruder_nozzle_info.get_layer_filament_sequences().size();
        for (int layer_id = 0; layer_id < layer_nums; layer_id++) {
            std::vector<int> extruders = extruder_nozzle_info.get_used_extruders(layer_id);
            ret.first = extruders.size() - 1;

            for (auto ext_id : extruders) {
                int nozzles = extruder_nozzle_info.get_used_nozzles_in_extruder(ext_id, layer_id).size();
                ret.second += nozzles;
            }
            ret.second  = std::max(0, ret.second - ret.first);
        }
        return ret;
    }

    std::map<int,std::vector<int>> build_extruder_nozzle_list(const std::vector<MultiNozzleUtils::NozzleInfo>& nozzle_list)
    {
        std::map<int, std::vector<int>> ret;
        for (auto& nozzle : nozzle_list) {
            ret[nozzle.extruder_id].emplace_back(nozzle.group_id);
        }

        for (auto& elem : ret)
            std::sort(elem.second.begin(), elem.second.end());
        return ret;
    }

    std::vector<int> update_used_filament_values(const std::vector<int>& old_values, const std::vector<int>& new_values, const std::vector<unsigned int>& used_filaments)
    {
        std::vector<int> res = old_values;
        for (size_t i = 0; i < used_filaments.size(); ++i) {
            // Orca: guard against filament ids beyond the map sizes (possible with
            // mis-normalized per-filament arrays from CLI inputs); skip instead of UB.
            if (used_filaments[i] >= res.size() || used_filaments[i] >= new_values.size())
                continue;
            res[used_filaments[i]] = new_values[used_filaments[i]];
        }
        return res;
    }
}
}