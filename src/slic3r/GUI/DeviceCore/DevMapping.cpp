#include "libslic3r/ProjectTask.hpp"
#include <cstdlib>
#include <cassert>
#include <cstdio>
#include <boost/log/trivial.hpp>
#include <limits>

#include <algorithm>
#include <map>
#include <optional>
#include <vector>
#include <string>
#include <utility>
#include <wx/app.h>
#include <wx/colour.h>
#include <set>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "DevMapping.h"
#include "DevFilaSystem.h"
#include "DevNozzleSystem.h"
#include "DevUtil.h"

// TODO: remove this include
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GuiColor.hpp"

namespace Slic3r
{
    // A printer addresses one external virtual tray per live extruder, so ids 255, 254, 253, ... are
    // extruders 0, 1, 2, ... .

    // Extruder a virtual (external spool) tray id feeds: VIRTUAL_TRAY_MAIN_ID - tray_id.
    // Returns -1 for an empty, non-numeric or out-of-range id.
    static int _virtual_tray_extruder_id(const std::string& tray_id)
    {
        if (tray_id.empty())
            return -1;
        for (char c : tray_id)
        {
            if (c < '0' || c > '9')
                return -1;
        }
        try
        {
            const int vt_id = std::stoi(tray_id);
            if (vt_id < 0 || vt_id > VIRTUAL_TRAY_MAIN_ID)
                return -1;
            return VIRTUAL_TRAY_MAIN_ID - vt_id;
        }
        catch (...)
        {
            return -1;
        }
    }

    // The reported virtual tray with this id, or nullptr. A synthetic topology filler
    // (is_slot_placeholder) only makes the slot addressable and does not count as reported.
    static const DevAmsTray* _reported_virtual_tray_slot(const MachineObject* obj, const std::string& tray_id)
    {
        if (obj == nullptr || tray_id.empty())
            return nullptr;
        for (const auto& tray : obj->vt_slot)
        {
            if (!tray.is_slot_placeholder && tray.id == tray_id)
                return &tray;
        }
        return nullptr;
    }

    // A generic printer may expose one AMS unit / external slot per extruder. When both legacy
    // flags of a category are enabled (the sidebar sync call uses both AMS and both external flags)
    // every extruder participates; when only one side is enabled (a split request) keep to that
    // side's legacy extruder (right = main = 0, left = deputy = 1), so the N slots do
    // not leak across sides. A caller that maps one extruder at a time states it explicitly with
    // only_extruder_id, which takes precedence over these side flags.
    static bool _generic_extruder_in_selected_side(int extruder_id, bool use_right, bool use_left)
    {
        if (use_right && use_left)
            return true;
        if (use_right)
            return extruder_id == MAIN_EXTRUDER_ID;
        if (use_left)
            return extruder_id == DEPUTY_EXTRUDER_ID;
        return false;
    }

    bool DevMappingUtil::has_ext_and_ams_on_one_hotend(MachineObject* obj, const std::vector<FilamentInfo>& mapping)
    {
        // Key: the rack position a slot feeds, where the printer has a direct-connected rack and the slot feeds one;
        // otherwise the extruder. Value: {from an AMS, from an external spool}.
        std::map<std::pair<bool, int>, std::pair<bool, bool>> feeds;
        for (const FilamentInfo& item : mapping) {
            if (item.ams_id.empty()) continue;

            const bool is_ext = obj ? obj->is_vt_slot_id(item.ams_id) : devPrinterUtil::IsVirtualSlot(item.ams_id);
            std::pair<bool, int> key{false, obj ? obj->get_extruder_id_by_ams_id(item.ams_id) : 0};
            if (obj && obj->GetNozzleSystem() && item.get_ams_id() >= 0) {
                const DevAmsSlotId slot{item.get_ams_id(), std::max(item.get_slot_id(), 0)};
                if (const std::optional<int> addr = obj->GetNozzleSystem()->GetRackPositionByBindSlot(slot)) { key = {true, *addr}; }
            }
            auto& feed = feeds[key];
            (is_ext ? feed.second : feed.first) = true;
            if (feed.first && feed.second) { return true; }
        }
        return false;
    }

    bool DevMappingUtil::is_valid_mapping_result(const MachineObject* obj, std::vector<FilamentInfo>& result, bool check_empty_slot)
    {
        if (result.empty()) return false;

        // An invalid target is fully unmapped, so validating the same result again stays rejected
        // instead of reading stale target identifiers as an already-unmapped entry.
        const auto clear_target = [](FilamentInfo& info) {
            info.tray_id = -1;
            info.ams_id.clear();
            info.slot_id.clear();
        };

        for (int i = 0; i < result.size(); i++)
        {
            // invalid mapping result
            if (result[i].tray_id < 0)
            {
                if (result[i].ams_id.empty() && result[i].slot_id.empty())
                {
                    return false;
                }
                clear_target(result[i]);
                return false;
            }
            else
            {

                auto ams_item = obj->GetFilaSystem()->GetAmsById(result[i].ams_id);
                if (ams_item == nullptr)
                {
                    // A reported external holder may have unknown contents.
                    // A missing, synthetic or confirmed empty holder is invalid.
                    const DevAmsTray* virtual_tray =
                        _reported_virtual_tray_slot(obj, result[i].ams_id);
                    if (virtual_tray == nullptr || virtual_tray->is_empty)
                    {
                        clear_target(result[i]);
                        return false;
                    }
                }
                else
                {
                    if (check_empty_slot)
                    {
                        auto tray_item = ams_item->GetTrays().find(result[i].slot_id);
                        if (tray_item == ams_item->GetTrays().end())
                        {
                            clear_target(result[i]);
                            return false;
                        }
                        else
                        {
                            if (!tray_item->second->has_spool())
                            {
                                clear_target(result[i]);
                                return false;
                            }
                        }
                    }
                }
            }
        }
        return true;
    }

    // calc distance map
    struct DisValue {
        int  tray_id;
        float distance;
        bool  is_same_color = true;
        bool  is_type_match = true;
    };

    static void _parse_tray_info(int ams_id, int slot_id, DevAmsTray tray, FilamentInfo& result)
    {
        result.color = tray.color;
        result.type = tray.get_filament_type();
        result.filament_id = tray.setting_id;
        result.ctype = tray.ctype;
        result.colors = tray.cols;

        /*for new ams mapping*/
        result.ams_id = std::to_string(ams_id);
        result.slot_id = std::to_string(slot_id);
    }

    int DevMappingUtil::ams_filament_mapping(const MachineObject* obj, const std::vector<FilamentInfo>& filaments, std::vector<FilamentInfo>& result, std::vector<bool> map_opt, std::vector<int> exclude_id, bool nozzle_has_ams_then_ignore_ext, std::optional<int> only_extruder_id)
    {
        if (filaments.empty())
            return -1;

        /////////////////////////
        // Step 1: collect filaments in machine
        std::map<int, FilamentInfo> tray_filaments; // tray_index : tray_color

        // Extruders whose AMS filament participates in this mapping, so the matching external spool can
        // be suppressed.
        std::set<int> generic_extruders_with_ams;

        // A slot is keyed by its pair, and each lane is offered only for the tools it reaches.
        const auto& ams_list = obj->GetFilaSystem()->GetAmsList();
        for (auto ams = ams_list.begin(); ams != ams_list.end(); ams++)
        {
            std::string ams_id = ams->second->GetAmsId();
            const int   ams_id_int = atoi(ams->first.c_str());
            for (auto tray = ams->second->GetTrays().begin(); tray != ams->second->GetTrays().end(); tray++)
            {
                int ams_id = ams_id_int;
                int tray_id = atoi(tray->first.c_str());
                const int tray_index = opcp_slot_key(ams_id, tray_id);

                // skip exclude id
                for (int i = 0; i < exclude_id.size(); i++)
                {
                    if (tray_index == exclude_id[i])
                        continue;
                }
                // push
                FilamentInfo info;
                if (tray->second->is_tray_info_ready())
                {
                    _parse_tray_info(ams_id, tray_id, *(tray->second), info);
                    info.id = tray_index;
                }

                bool ams_valid = false;
                // A generic unit is bound to its own extruder, so it takes part whenever the
                // request covers that extruder. A caller that maps one extruder at a time names
                // it explicitly; otherwise the legacy side flags select the participating sides.
                const bool ams_enabled = map_opt[MappingOption::USE_RIGHT_AMS] || map_opt[MappingOption::USE_LEFT_AMS];
                for (int extruder_id : ams->second->GetLaneTools(tray_id))
                {
                    const bool extruder_selected = only_extruder_id.has_value()
                        ? extruder_id == *only_extruder_id
                        : _generic_extruder_in_selected_side(extruder_id, map_opt[MappingOption::USE_RIGHT_AMS], map_opt[MappingOption::USE_LEFT_AMS]);
                    if (extruder_selected && ams_enabled)
                    {
                        ams_valid = true;
                        generic_extruders_with_ams.insert(extruder_id);
                    }
                }

                if (ams_valid)
                {
                    tray_filaments.emplace(std::make_pair(tray_index, info));
                }
            }
        }

        if (map_opt[MappingOption::USE_RIGHT_EXT] || map_opt[MappingOption::USE_LEFT_EXT])
        {
            const auto allowed = obj->GetFilaSystem()->GetMappableExtSpoolIds();
            const bool sole_rack = obj->GetNozzleSystem()->IsRackOnSoleExtruder();
            for (auto tray : obj->vt_slot)
            {
                // A reported id-only holder remains a candidate. Synthetic
                // placeholders and confirmed empty holders do not.
                if (tray.is_slot_placeholder || tray.is_empty)
                {
                    continue;
                }
                // Generic: every present virtual tray is the external spool of the extruder it
                // addresses (VIRTUAL_TRAY_MAIN_ID - tray.id): 255 -> 0, 254 -> 1, ... . An
                // explicit extruder filter selects only that extruder's spool; otherwise keep
                // to the selected side when only one legacy flag is enabled. Drop the spool when
                // its extruder already has AMS filament in this mapping and suppression is on.
                const int ordinal = _virtual_tray_extruder_id(tray.id);
                if (ordinal < 0 ||
                    (allowed && std::find(allowed->begin(), allowed->end(), tray.id) == allowed->end()))
                {
                    continue;
                }
                const int extruder_id = sole_rack ? MAIN_EXTRUDER_ID : ordinal;
                const bool extruder_selected = only_extruder_id.has_value()
                    ? extruder_id == *only_extruder_id
                    : _generic_extruder_in_selected_side(extruder_id, map_opt[MappingOption::USE_RIGHT_EXT], map_opt[MappingOption::USE_LEFT_EXT]);
                if (!extruder_selected)
                {
                    continue;
                }
                if (nozzle_has_ams_then_ignore_ext && !sole_rack &&
                    generic_extruders_with_ams.count(extruder_id) != 0)
                {
                    continue;
                }

                FilamentInfo info;
                // An external spool is addressed by its virtual tray id (255 -> extruder 0, 254 -> 1, ...).
                info.tray_id = info.id = atoi(tray.id.c_str());
                _parse_tray_info(info.id, 0, tray, info);
                tray_filaments.emplace(std::make_pair(info.tray_id, info));
            }
        }

        /////////////////////////
        // Step 2: collect the distances of filaments_in_slicing to filaments_in_machine
        char buffer[256];
        std::vector<std::vector<DisValue>> distance_map;

        // print title
        ::sprintf(buffer, "F(id)");
        std::string line = std::string(buffer);
        for (auto tray = tray_filaments.begin(); tray != tray_filaments.end(); tray++)
        {
            ::sprintf(buffer, "   AMS%02d", tray->second.id + 1);
            line += std::string(buffer);
        }
        BOOST_LOG_TRIVIAL(info) << "ams_mapping_distance:" << line;// Print the collected filaments

        for (int i = 0; i < filaments.size(); i++)
        {
            std::vector<DisValue> rol;
            ::sprintf(buffer, "F(%02d)", filaments[i].id + 1);
            line = std::string(buffer);
            for (auto tray = tray_filaments.begin(); tray != tray_filaments.end(); tray++)
            {
                DisValue val;
                val.tray_id = tray->second.id;
                wxColour c = wxColour(filaments[i].color);
                wxColour tray_c = DevAmsTray::decode_color(tray->second.color);
                val.distance = GUI::calc_color_distance(c, tray_c);
                if (filaments[i].type != tray->second.type)
                {
                    val.distance = 999999;
                    val.is_type_match = false;
                }
                else
                {
                    if (c.Alpha() != tray_c.Alpha())
                        val.distance = 999999;
                    val.is_type_match = true;
                }
                ::sprintf(buffer, "  %6.0f", val.distance);
                line += std::string(buffer);
                rol.push_back(val);
            }
            BOOST_LOG_TRIVIAL(info) << "ams_mapping_distance:" << line;
            distance_map.push_back(rol);
        }

        /////////////////////////
        // Step 3: do mapping algorithm

        // setup the mapping result
        for (int i = 0; i < filaments.size(); i++)
        {
            FilamentInfo info;
            info.id = filaments[i].id;
            info.tray_id = -1;
            info.type = filaments[i].type;
            info.filament_id = filaments[i].filament_id;
            result.push_back(info);
        }

        // traverse the mapping
        std::set<int> picked_src;
        std::set<int> picked_tar;
        for (int k = 0; k < distance_map.size(); k++)
        {
            float min_val = std::numeric_limits<float>::max();
            int picked_src_idx = -1;
            int picked_tar_idx = -1;
            for (int i = 0; i < distance_map.size(); i++)
            {
                if (picked_src.find(i) != picked_src.end())
                    continue;

                // try to mapping to different tray
                for (int j = 0; j < distance_map[i].size(); j++)
                {
                    if (picked_tar.find(j) != picked_tar.end())
                    {
                        if (distance_map[i][j].is_same_color
                            && distance_map[i][j].is_type_match
                            && distance_map[i][j].distance < (float)0.0001)
                        {
                            min_val = distance_map[i][j].distance;
                            picked_src_idx = i;
                            picked_tar_idx = j;
                            tray_filaments[picked_tar_idx].distance = min_val;
                        }
                        continue;
                    }

                    if (distance_map[i][j].is_same_color
                        && distance_map[i][j].is_type_match)
                    {
                        if (min_val > distance_map[i][j].distance)
                        {

                            min_val = distance_map[i][j].distance;
                            picked_src_idx = i;
                            picked_tar_idx = j;
                            tray_filaments[picked_tar_idx].distance = min_val;
                        }
                        else if (min_val == distance_map[i][j].distance && filaments[picked_src_idx].filament_id != tray_filaments[picked_tar_idx].filament_id && filaments[i].filament_id == tray_filaments[j].filament_id)
                        {

                            picked_src_idx = i;
                            picked_tar_idx = j;
                        }
                    }
                }

                // take a retry to mapping to used tray
                if (picked_src_idx < 0 || picked_tar_idx < 0)
                {
                    for (int j = 0; j < distance_map[i].size(); j++)
                    {
                        if (distance_map[i][j].is_same_color && distance_map[i][j].is_type_match)
                        {
                            if (min_val > distance_map[i][j].distance)
                            {
                                min_val = distance_map[i][j].distance;
                                picked_src_idx = i;
                                picked_tar_idx = j;
                                tray_filaments[picked_tar_idx].distance = min_val;
                            }
                            else if (min_val == distance_map[i][j].distance && filaments[picked_src_idx].filament_id != tray_filaments[picked_tar_idx].filament_id && filaments[i].filament_id == tray_filaments[j].filament_id)
                            {
                                picked_src_idx = i;
                                picked_tar_idx = j;
                            }
                        }
                    }
                }
            }

            if (picked_src_idx >= 0 && picked_tar_idx >= 0)
            {
                auto tray = tray_filaments.find(distance_map[k][picked_tar_idx].tray_id);

                if (tray != tray_filaments.end())
                {
                    result[picked_src_idx].tray_id = tray->first;

                    result[picked_src_idx].color = tray->second.color;
                    result[picked_src_idx].type = tray->second.type;
                    result[picked_src_idx].distance = tray->second.distance;
                    result[picked_src_idx].filament_id = tray->second.filament_id;
                    result[picked_src_idx].ctype = tray->second.ctype;
                    result[picked_src_idx].colors = tray->second.colors;

                    /*for new ams mapping*/
                    result[picked_src_idx].ams_id = tray->second.ams_id;
                    result[picked_src_idx].slot_id = tray->second.slot_id;
                }

                ::sprintf(buffer, "ams_mapping, picked F(%02d) AMS(%02d), distance=%6.0f", picked_src_idx + 1, picked_tar_idx + 1,
                    distance_map[picked_src_idx][picked_tar_idx].distance);
                BOOST_LOG_TRIVIAL(info) << std::string(buffer);
                picked_src.insert(picked_src_idx);
                picked_tar.insert(picked_tar_idx);
            }
        }

        // Orca: special cases that no AMS available, we select ext slot automatically because we don't have other choice anyway
        if (tray_filaments.size() == 1 &&
            obj->is_vt_slot_id(tray_filaments.begin()->second.ams_id)) {
            auto ext_tray = tray_filaments.begin();
            for (auto & r : result) {
                if (r.tray_id < 0) {
                    r.tray_id = ext_tray->first;

                    r.color = ext_tray->second.color;
                    r.type = ext_tray->second.type;
                    r.distance = ext_tray->second.distance;
                    r.filament_id = ext_tray->second.filament_id;
                    r.ctype = ext_tray->second.ctype;
                    r.colors = ext_tray->second.colors;

                    /*for new ams mapping*/
                    r.ams_id = ext_tray->second.ams_id;
                    r.slot_id = ext_tray->second.slot_id;
                }
            }
        }

        //check ams mapping result
        if (DevMappingUtil::is_valid_mapping_result(obj, result, true))
        {
            return 0;
        }

        /* for (auto it = result.begin(); it != result.end(); it++) {//This code has never been effective before 2025.03.18
             if (it->distance >= 6000) {
                 it->tray_id = -1;
             }
         }*/
        return 0;
    }

}
