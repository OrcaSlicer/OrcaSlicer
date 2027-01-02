#include "FilamentMapPanel.hpp"
#include "libslic3r/AdaptiveLayerMerge.hpp"
#include <wx/choice.h>
#include <wx/defs.h>
#include <utility>
#include <wx/stattext.h>
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "Widgets/MultiNozzleSync.hpp" // manuallySetNozzleCount producer for extruder_nozzle_stats
#include <algorithm>
#include <wx/colour.h>
#include "libslic3r/Config.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/Print.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/CalibUtils.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <vector>
#include <cstddef>
#include <string>
#include <utility>
#include <wx/chartype.h>
#include "slic3r/GUI/DragDropPanel.hpp"
#include <cassert>
#include <wx/anybutton.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/timer.h>
#include <wx/object.h>
#include <wx/string.h>
#include <wx/sizer.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include <wx/utils.h>
#include <wx/window.h>
#include "wx/graphics.h"

namespace Slic3r { namespace GUI {

static const wxColour BgNormalColor  = wxColour("#FFFFFF");
static const wxColour BgSelectColor  = wxColour("#E5F0EE"); // ORCA
static const wxColour BgDisableColor = wxColour("#CECECE");

static const wxColour BorderNormalColor   = wxColour("#CECECE");
static const wxColour BorderSelectedColor = wxColour("#009688");
static const wxColour BorderDisableColor  = wxColour("#EEEEEE");

static const wxColour TextNormalBlackColor = wxColour("#262E30");
static const wxColour TextNormalGreyColor = wxColour("#6B6B6B");
static const wxColour TextDisableColor = wxColour("#CECECE");
static const wxColour TextErrorColor = wxColour("#E14747");

wxDEFINE_EVENT(wxEVT_INVALID_MANUAL_MAP, wxCommandEvent);

// The edited printer's extruder_max_nozzle_count, none where it lacks the option.
static std::vector<int> max_nozzle_counts(const PresetBundle &preset_bundle)
{
    const auto *opt = preset_bundle.printers.get_edited_preset().config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    return opt != nullptr ? opt->values : std::vector<int>();
}

// Orca: whether the edited printer has an extruder that can physically carry several nozzles
// (only such extruders track a per-volume-type nozzle inventory worth validating against).
static bool printer_has_multi_nozzle_extruder()
{
    return has_multi_nozzle_extruder(max_nozzle_counts(*wxGetApp().preset_bundle));
}

static bool groups_filaments_onto_nozzles(PresetBundle &preset_bundle)
{
    return Machine::from_bambu_flag(preset_bundle.is_bbl_vendor()).groups_filaments_onto_nozzles();
}

static bool takes_filament_mapping()
{
    Plater *plater = wxGetApp().plater();
    return plater != nullptr && plater->get_partplate_list().get_current_fff_print().takes_filament_mapping();
}

bool selected_printer_assigns_tools()
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr &&
           filament_map_assigns_tools(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), takes_filament_mapping());
}

std::vector<LaneFeed> selected_printer_default_lane_feeds()
{
    PresetBundle &preset_bundle = *wxGetApp().preset_bundle;
    return default_lane_feeds(preset_bundle.printers.get_edited_preset().config, groups_filaments_onto_nozzles(preset_bundle), takes_filament_mapping());
}

bool selected_printer_groups_filaments()
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr &&
           groups_filaments(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), takes_filament_mapping());
}

bool selected_printer_has_one_tool_rack()
{
    const PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr && is_one_tool_rack(preset_bundle->printers.get_edited_preset().config);
}

RackHotends selected_printer_rack_hotends()
{
    if (!selected_printer_has_one_tool_rack())
        return {};
    DynamicPrintConfig full_config = wxGetApp().preset_bundle->full_config();
    // As Print::apply() does: it drops the nozzle sizes chosen for filaments that the rack does not have.
    full_config.normalize_fdm_1();
    PrintConfig config;
    config.apply(full_config, true);
    const MachineTopology topology = describe_topology(config, full_config);
    RackHotends           rack;
    rack.hotends             = MultiNozzleUtils::build_nozzle_list(topology);
    rack.one_lane_per_hotend = topology.feeds_each_nozzle(0);
    for (size_t idx = 0; idx < config.filament_colour.values.size(); ++idx)
        rack.filament_diameters.push_back(format_diameter_to_str(nozzle_diameter_for_filament(config, int(idx) + 1, true)));
    if (!multi_nozzle_diameter_mode_enabled(full_config))
        MultiNozzleUtils::leave_out_other_sizes(rack.hotends, config.nozzle_diameter.values);
    rack.capacities          = MultiNozzleUtils::rack_hotend_capacities(topology, rack.hotends);
    if (Plater *plater = wxGetApp().plater(); plater != nullptr && plater->get_machine_sync_status())
        MultiNozzleUtils::add_reported_rack_places(rack.capacities, rack.hotends,
                                                   MultiNozzleUtils::rack_loaded_filaments_by_group(topology, rack.hotends, plater->get_nozzle_loaded_filament_info()));
    return rack;
}

// The flow types each filament of the project has no settings for, as slicing checks it. Slicing keeps only the tool's flow
// types of the printer's variant list; each hotend of a rack has its own flow type, so the whole list is kept.
static std::map<int, std::set<NozzleVolumeType>> rack_unprintable_flow(size_t filament_count)
{
    const DynamicPrintConfig full_config = wxGetApp().preset_bundle->full_config(false);
    const auto              *variants    = full_config.option<ConfigOptionStrings>("printer_extruder_variant");
    if (variants == nullptr)
        return {};
    std::vector<unsigned int> filaments(filament_count);
    std::iota(filaments.begin(), filaments.end(), 0u);
    return filament_unprintable_flow(full_config, variants->values, filaments);
}

static std::vector<unsigned int> zero_based(const std::vector<int> &filament_ids)
{
    std::vector<unsigned int> filaments;
    for (int filament_id : filament_ids)
        if (filament_id >= 1)
            filaments.push_back(unsigned(filament_id - 1));
    return filaments;
}

static std::vector<int> rack_volume_map(const RackHotends &rack, const std::vector<int> &nozzle_map, std::vector<int> volume_map)
{
    for (size_t idx = 0; idx < nozzle_map.size(); ++idx)
        if (nozzle_map[idx] >= 0 && size_t(nozzle_map[idx]) < rack.hotends.size())
            volume_map[idx] = int(rack.hotends[size_t(nozzle_map[idx])].volume_type);
    return volume_map;
}

// The reason to give for a map that check_rack_map() refuses.
static wxString rack_map_error(const RackHotends &rack, const MultiNozzleUtils::RackMapProblem &problem)
{
    using Kind = MultiNozzleUtils::RackMapProblem::Kind;
    if (problem.kind == Kind::NoHotend || problem.hotend < 0 || size_t(problem.hotend) >= rack.hotends.size())
        return _L("The rack has no hotend that this print can use. Install one, or sync the hotends from the printer.");
    if (problem.kind == Kind::NoSettings)
        // TRN %1% is a filament's number, %2% a hotend's number, %3% the hotend's flow type, such as TPU285.
        return format_wxstr(_L("Filament %1% has no settings for Hotend %2% (%3%). Move it to another hotend."), problem.filament + 1,
                            problem.hotend + 1, get_nozzle_volume_type_name(rack.hotends[size_t(problem.hotend)].volume_type));
    if (problem.kind == Kind::WrongSize)
        // TRN %1% is a filament's number, %2% the nozzle diameter in mm it is sliced for, %3% a hotend's number, %4% the hotend's
        // nozzle diameter in mm.
        return format_wxstr(_L("Filament %1% needs a %2% mm nozzle, but Hotend %3% has a %4% mm one. Move it to another hotend."), problem.filament + 1,
                            rack.filament_diameters[size_t(problem.filament)], problem.hotend + 1, rack.hotends[size_t(problem.hotend)].diameter);
    const int capacity = rack.capacities[size_t(problem.hotend)];
    // TRN %1% is a hotend's number. %2% is how many filaments it can hold in one print: one for each lane that feeds it.
    return format_wxstr(_L_PLURAL("Hotend %1% can hold %2% filament in one print. Move the others to another hotend.",
                                  "Hotend %1% can hold %2% filaments in one print. Move the others to another hotend.", capacity),
                        problem.hotend + 1, capacity);
}

CustomRackMap custom_rack_map(const PartPlate &plate, std::vector<int> nozzle_map, bool keep_full)
{
    CustomRackMap     map;
    const RackHotends rack = selected_printer_rack_hotends();
    const size_t      filament_count = wxGetApp().preset_bundle->project_config.option<ConfigOptionStrings>("filament_colour")->values.size();
    if (nozzle_map.size() < filament_count)
        nozzle_map.resize(filament_count, -1);
    const std::vector<std::vector<unsigned int>>    prints      = {zero_based(plate.get_extruders(true))};
    const std::map<int, std::set<NozzleVolumeType>> unprintable = rack_unprintable_flow(nozzle_map.size());
    map.nozzle_map = MultiNozzleUtils::place_filaments_on_rack(rack.hotends, rack.capacities, nozzle_map, prints, unprintable, keep_full, rack.filament_diameters);
    map.volume_map = rack_volume_map(rack, map.nozzle_map, std::vector<int>(nozzle_map.size(), int(nvtStandard)));
    if (const auto problem = MultiNozzleUtils::check_rack_map(rack.hotends, rack.capacities, rack.one_lane_per_hotend, map.nozzle_map, prints, unprintable,
                                                             rack.filament_diameters))
        map.error = rack_map_error(rack, *problem);
    return map;
}

CustomRackMap new_custom_rack_map(const PartPlate &plate)
{
    return custom_rack_map(plate, plate.get_filament_nozzle_maps(), false);
}

void set_custom_rack_map(PartPlate &plate, const CustomRackMap &map)
{
    plate.set_filament_maps(std::vector<int>(map.nozzle_map.size(), 1));
    plate.set_filament_nozzle_maps(map.nozzle_map);
    plate.set_filament_volume_maps(map.volume_map);
}

// The custom rack map that keeps what still works of the plate's own, none where the plate has no such map.
static std::optional<CustomRackMap> fitted_custom_rack_map(const PartPlate &plate)
{
    if (plate.get_filament_map_mode() != fmmNozzleManual || !selected_printer_has_one_tool_rack())
        return std::nullopt;
    auto slots = plate.get_filament_nozzle_maps();
    // A partial multi-diameter map is intentional. The slicer validates the pins and
    // groups the remaining filaments using the latest loaded spools.
    const auto& bundle = *wxGetApp().preset_bundle;
    if (multi_nozzle_diameter_mode_enabled(bundle.project_config) &&
        (slots.size() < bundle.filament_presets.size() || std::find(slots.begin(), slots.end(), -1) != slots.end()))
        return std::nullopt;
    if (slots.empty())
        return new_custom_rack_map(plate);
    return custom_rack_map(plate, std::move(slots), true);
}

bool fit_custom_rack_map(PartPlate &plate)
{
    const std::optional<CustomRackMap> map = fitted_custom_rack_map(plate);
    if (!map || !map->error.empty())
        return false;
    const std::vector<int> old_nozzle_map = plate.get_filament_nozzle_maps();
    if (old_nozzle_map == map->nozzle_map && plate.get_filament_volume_maps() == map->volume_map &&
        plate.get_filament_maps() == std::vector<int>(map->nozzle_map.size(), 1))
        return false;
    set_custom_rack_map(plate, *map);
    const std::vector<unsigned int> used = zero_based(plate.get_extruders(true));
    return std::any_of(used.begin(), used.end(), [&](unsigned int filament) {
        return filament < old_nozzle_map.size() && filament < map->nozzle_map.size() && old_nozzle_map[filament] != map->nozzle_map[filament];
    });
}

wxString custom_rack_map_error(const PartPlate &plate)
{
    const std::optional<CustomRackMap> map = fitted_custom_rack_map(plate);
    return map ? map->error : wxString();
}

bool selected_printer_shows_filament_map()
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr &&
           shows_filament_map(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), takes_filament_mapping());
}

FilamentMapMode selected_printer_custom_map_mode() { return selected_printer_has_one_tool_rack() ? fmmNozzleManual : fmmManual; }

FilamentMapRackPanel::FilamentMapRackPanel(wxWindow                       *parent,
                                           const std::vector<std::string> &color,
                                           const std::vector<std::string> &type,
                                           const std::vector<int>         &filament_list,
                                           const std::vector<int>         &filament_nozzle_map,
                                           const std::vector<int>         &filament_volume_map,
                                           const RackHotends              &rack,
                                           const std::vector<std::vector<int>> &plate_filaments,
                                           bool                            is_custom_map)
    : wxPanel(parent), m_rack(rack), m_filament_nozzle_map(filament_nozzle_map), m_filament_volume_map(filament_volume_map)
{
    // DragDropPanel tells the ancestor of this name that a drop finished.
    SetName(wxT("FilamentMapManualPanel"));
    SetBackgroundColour(BgNormalColor);
    m_filament_nozzle_map.resize(color.size(), 0);
    m_filament_volume_map.resize(color.size(), 0);

    const std::vector<unsigned int> used_filaments = zero_based(filament_list);
    m_unprintable_flow                             = rack_unprintable_flow(color.size());
    for (const std::vector<int> &filaments : plate_filaments)
        m_prints.push_back(zero_based(filaments));
    if (m_prints.empty())
        m_prints.push_back(used_filaments);
    // A map from an earlier slice or the project's default of the first hotend for all is a starting point, and so is a
    // custom map on a rack with a lane for each hotend. On a shared path the user can have put any number on a hotend.
    m_filament_nozzle_map = MultiNozzleUtils::place_filaments_on_rack(m_rack.hotends, m_rack.capacities, m_filament_nozzle_map, m_prints,
                                                                      m_unprintable_flow, is_custom_map && !m_rack.one_lane_per_hotend, m_rack.filament_diameters);

    auto top_sizer   = new wxBoxSizer(wxVERTICAL);
    auto description = new Label(this, _L("We will slice according to this grouping method:"));
    description->Wrap(FromDIP(520));
    top_sizer->Add(description, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    top_sizer->AddSpacer(FromDIP(8));

    // The zones stay direct children of this panel: a drop lays out the zone's grandparent.
    auto zone_sizer = new wxGridSizer(3, FromDIP(8), FromDIP(8));
    m_zones.assign(m_rack.hotends.size(), nullptr);
    for (size_t idx = 0; idx < m_rack.hotends.size(); ++idx) {
        const MultiNozzleUtils::NozzleInfo &hotend = m_rack.hotends[idx];
        if (!hotend.installed)
            continue;
        // TRN Title of a drop zone in the filament grouping dialog for a printer with a hotend rack. %1% is the hotend's
        // number, %2% its nozzle diameter in mm, %3% its flow type, such as Standard or High Flow.
        const wxString title = format_wxstr(_L("Hotend %1% (%2% mm, %3%)"), idx + 1, hotend.diameter,
                                            get_nozzle_volume_type_name(hotend.volume_type));
        m_zones[idx]         = new DragDropPanel(this, title, false, true, true);
        // Wide enough for the title. A fixed width only: the height follows the zone's filaments.
        m_zones[idx]->SetMinSize({std::max(FromDIP(170), m_zones[idx]->GetBestSize().x), -1});
        zone_sizer->Add(m_zones[idx], 0, wxEXPAND);
    }

    for (unsigned int filament : used_filaments)
        if (filament < color.size() && installed(m_filament_nozzle_map[filament]))
            m_zones[size_t(m_filament_nozzle_map[filament])]->AddColorBlock(Hex2Color(color[filament]), type[filament], int(filament) + 1);
    top_sizer->Add(zone_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));

    auto tips = new Label(this, _L("Tip: You can drag the filaments to reassign them to different nozzles."));
    tips->SetFont(Label::Body_14);
    tips->SetForegroundColour(TextNormalGreyColor);
    tips->Wrap(FromDIP(520));
    top_sizer->AddSpacer(FromDIP(20));
    top_sizer->Add(tips, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));

    m_errors = new Label(this, "");
    m_errors->SetFont(Label::Body_13);
    m_errors->SetForegroundColour(TextErrorColor);
    top_sizer->AddSpacer(FromDIP(10));
    top_sizer->Add(m_errors, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    m_errors->Hide();

    Bind(wxEVT_DRAG_DROP_COMPLETED, [this](wxCommandEvent &event) {
        CheckMap();
        event.Skip();
    });

    SetSizer(top_sizer);
    // A minimum width replaces the width the zones need, so it has to include that.
    SetMinSize(wxSize(std::max(FromDIP(580), top_sizer->CalcMin().x), -1));
    Layout();
    Fit();
    GUI::wxGetApp().UpdateDarkUIWin(this);
}

bool FilamentMapRackPanel::installed(int hotend) const
{
    return hotend >= 0 && size_t(hotend) < m_zones.size() && m_zones[size_t(hotend)] != nullptr;
}

wxString FilamentMapRackPanel::MapError() const
{
    const auto problem = MultiNozzleUtils::check_rack_map(m_rack.hotends, m_rack.capacities, m_rack.one_lane_per_hotend,
                                                          GetFilamentNozzleMaps(), m_prints, m_unprintable_flow, m_rack.filament_diameters);
    return problem ? rack_map_error(m_rack, *problem) : wxString();
}

void FilamentMapRackPanel::CheckMap()
{
    const wxString error = MapError();
    m_errors->SetLabel(error);
    m_errors->Wrap(FromDIP(520));
    m_errors->Show(!error.empty());
    Layout();
    Fit();
    if (GetParent()) {
        GetParent()->Layout();
        GetParent()->Fit();
    }
    wxCommandEvent event(wxEVT_INVALID_MANUAL_MAP);
    event.SetInt(error.empty() ? 1 : 0);
    event.SetEventObject(this);
    GetEventHandler()->ProcessEvent(event);
}

bool FilamentMapRackPanel::Show(bool show)
{
    const bool changed = wxPanel::Show(show);
    if (show)
        CheckMap();
    return changed;
}

std::vector<int> FilamentMapRackPanel::GetFilamentMaps() const { return std::vector<int>(m_filament_nozzle_map.size(), 1); }

std::vector<int> FilamentMapRackPanel::GetFilamentNozzleMaps() const
{
    std::vector<int> nozzle_map = m_filament_nozzle_map;
    for (size_t idx = 0; idx < m_zones.size(); ++idx)
        if (m_zones[idx] != nullptr)
            for (int filament_id : m_zones[idx]->GetAllFilaments())
                if (filament_id >= 1 && size_t(filament_id) <= nozzle_map.size())
                    nozzle_map[size_t(filament_id) - 1] = int(idx);
    return nozzle_map;
}

std::vector<int> FilamentMapRackPanel::GetFilamentVolumeMaps() const
{
    return rack_volume_map(m_rack, GetFilamentNozzleMaps(), m_filament_volume_map);
}

NozzleInventory nozzle_inventory(const PresetBundle &preset_bundle)
{
    NozzleInventory inventory;
    inventory.max_nozzle_counts = max_nozzle_counts(preset_bundle);
    if (const auto *types = preset_bundle.project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type"))
        inventory.volume_types = types->values;
    if (const auto *stats = preset_bundle.printers.get_edited_preset().config.option<ConfigOptionStrings>("extruder_nozzle_stats"))
        inventory.nozzle_counts = get_extruder_nozzle_stats(stats->values);
    return inventory;
}

std::optional<NozzleShortage> manual_map_nozzle_shortage(const NozzleInventory  &inventory,
                                                         const std::vector<int> &filaments,
                                                         const std::vector<int> &filament_map,
                                                         const std::vector<int> &filament_volume_map)
{
    // Orca: only multi-nozzle extruders carry a meaningful nozzle inventory; validating a plain
    // dual-extruder printer against it would flag every grouping whenever the stats are stale.
    if (!has_multi_nozzle_extruder(inventory.max_nozzle_counts))
        return std::nullopt;
    const auto nozzle_count = [&inventory](int eid, NozzleVolumeType volume_type) {
        if (eid >= (int) inventory.nozzle_counts.size())
            return 0;
        const auto it = inventory.nozzle_counts[eid].find(volume_type);
        return it == inventory.nozzle_counts[eid].end() ? 0 : it->second;
    };
    // Whether a filament the plate prints goes to extruder `eid`; with `volume_type`, with that nozzle volume type.
    const auto prints_on = [&](int eid, std::optional<NozzleVolumeType> volume_type) {
        return std::any_of(filaments.begin(), filaments.end(), [&](int fid) {
            return fid >= 1 && fid - 1 < (int) filament_map.size() && (filament_map[fid - 1] - 1) == eid &&
                   (!volume_type || (fid - 1 < (int) filament_volume_map.size() &&
                                     filament_volume_map[fid - 1] == static_cast<int>(*volume_type)));
        });
    };
    for (int eid = 0; eid < (int) inventory.volume_types.size(); ++eid) {
        if (!prints_on(eid, std::nullopt))
            continue;
        const NozzleVolumeType extruder_volume_type = NozzleVolumeType(inventory.volume_types[eid]);
        if (extruder_volume_type != nvtHybrid) {
            if (nozzle_count(eid, extruder_volume_type) == 0)
                return NozzleShortage{eid, extruder_volume_type};
            continue;
        }
        for (const NozzleVolumeType needed : {NozzleVolumeType::nvtStandard, NozzleVolumeType::nvtHighFlow})
            if (prints_on(eid, needed) && nozzle_count(eid, needed) == 0)
                return NozzleShortage{eid, needed};
    }
    return std::nullopt;
}

// ---- Single-extruder hotend rack (Bambu Lab P3C) ----

bool is_rack_printer(const ConfigBase &config) { return is_single_extruder_rack(config); }

// The diameter the rack prints with outside the multi-diameter mode, as the inventory spells it.
static std::string rack_active_diameter(const ConfigBase &config)
{
    const auto *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    return diameters != nullptr && !diameters->values.empty() ? format_diameter_to_str(diameters->values.front()) : std::string();
}

// Installed nozzles of the active diameter by flow type; rack_fixed_nozzle_counts leaves the AMS-fed nozzle out.
static std::map<NozzleVolumeType, int> rack_nozzle_counts(const ConfigBase &config)
{
    return wxGetApp().preset_bundle->nozzle_inventory.counts(0, rack_active_diameter(config));
}

int rack_ams_nozzle_idx(const ConfigBase &config)
{
    if (!is_rack_printer(config))
        return -1;
    // Studio's ams_nozzle_idx printer option; its default, and the value of every rack profile, is slot 1.
    const auto *ams_idx_opt = config.option<ConfigOptionInts>("ams_nozzle_idx");
    const int   ams_idx     = ams_idx_opt != nullptr && !ams_idx_opt->values.empty() ? ams_idx_opt->values.front() : 0;
    const PresetBundle  &bundle = *wxGetApp().preset_bundle;
    const ExtruderSlots &slots  = bundle.nozzle_inventory.slots(0);
    if (ams_idx < 0 || ams_idx >= int(slots.size()) || slots[ams_idx].empty())
        return -1;
    // Studio (get_effective_ams_nozzle_idx_for_active_diameter): with one diameter for the whole print, an AMS-fed
    // nozzle of another diameter feeds nothing.
    if (!multi_nozzle_diameter_mode_enabled(bundle.project_config) && slots[ams_idx].diameter != rack_active_diameter(config))
        return -1;
    for (const auto &extruder : bundle.extruder_ams_counts)
        for (const auto &[slot_count, ams_count] : extruder)
            if (ams_count > 0)
                return ams_idx;
    return -1;
}

// Bambu Studio (get_ams_nozzle_label / get_fixed_nozzle_label): the nozzles by their 1-based rack slot.
static wxString get_ams_nozzle_label(int ams_index_0based)
{
    return wxString::Format(_L("Nozzle %s"), wxString::Format("%d", ams_index_0based + 1));
}

static wxString get_fixed_nozzle_label(int total_count, int ams_index_0based)
{
    std::vector<int> indices;
    for (int i = 0; i < total_count; ++i)
        if (i != ams_index_0based)
            indices.push_back(i);
    if (indices.empty())
        return _L("Nozzle");
    wxString indices_label;
    for (size_t i = 0; i < indices.size(); ++i) {
        const int start = indices[i] + 1;
        int       end   = start;
        while (i + 1 < indices.size() && indices[i + 1] == indices[i] + 1)
            end = indices[++i] + 1;
        if (!indices_label.empty())
            indices_label += "/";
        indices_label += start == end ? wxString::Format("%d", start) : wxString::Format("%d-%d", start, end);
    }
    return wxString::Format(_L("Nozzle %s"), indices_label);
}

// The fixed nozzles of the active diameter by flow type: the AMS-fed nozzle does not count (Bambu Studio:
// get_fixed_nozzle_counts_from_full_stat).
static std::map<NozzleVolumeType, int> rack_fixed_nozzle_counts(const ConfigBase &config, int ams_idx)
{
    std::map<NozzleVolumeType, int> counts = rack_nozzle_counts(config);
    const ExtruderSlots &slots = wxGetApp().preset_bundle->nozzle_inventory.slots(0);
    if (ams_idx >= 0 && ams_idx < int(slots.size()) && !slots[ams_idx].empty()) {
        auto it = counts.find(slots[ams_idx].volume_type);
        if (it != counts.end() && --it->second <= 0)
            counts.erase(it);
    }
    return counts;
}

std::vector<FilamentMapMode> get_single_ext_multi_nozzle_auto_modes(const ConfigBase &config)
{
    if (rack_ams_nozzle_idx(config) >= 0 || !multi_nozzle_diameter_mode_enabled(config))
        return {fmmAutoForFlush, fmmAutoForMatch};
    return {fmmAutoForMatch};
}

bool should_skip_filament_grouping(const ConfigBase &config)
{
    if (!is_rack_printer(config))
        return false;
    if (rack_ams_nozzle_idx(config) >= 0)
        return false;
    // Multi-diameter mode places each filament by the nozzle chosen in its row.
    if (multi_nozzle_diameter_mode_enabled(config))
        return true;
    // Even identical hotends have separate filament placement zones.
    return wxGetApp().preset_bundle->nozzle_inventory.slots(0).size() == 1;
}

bool edited_printer_is_rack()
{
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    return bundle != nullptr && is_rack_printer(bundle->printers.get_edited_preset().config);
}

bool rack_filament_grouping_shown()
{
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return false;
    const DynamicPrintConfig &printer = bundle->printers.get_edited_preset().config;
    if (!is_rack_printer(printer))
        return false;
    if (rack_ams_nozzle_idx(printer) >= 0)
        return true;
    if (multi_nozzle_diameter_mode_enabled(bundle->project_config))
        return false;
    return bundle->nozzle_inventory.slots(0).size() != 1;
}

bool can_customize_filament_grouping(const ConfigBase &config)
{
    if (!is_rack_printer(config))
        return true;
    // The nozzle chip of each filament row is the custom placement of the multi-diameter mode.
    if (multi_nozzle_diameter_mode_enabled(config))
        return false;
    // Bambu Studio: the filaments can be moved between the AMS-fed nozzle and the fixed nozzles.
    if (rack_ams_nozzle_idx(config) >= 0)
        return true;
    return selected_printer_rack_hotends().hotends.size() > 1;
}

FilamentMapMultiNozzlePanel::FilamentMapMultiNozzlePanel(wxWindow                       *parent,
                                                         const std::vector<std::string> &color,
                                                         const std::vector<std::string> &type,
                                                         const std::vector<int>         &filament_list,
                                                         const std::vector<int>         &filament_map,
                                                         const std::vector<int>         &filament_volume_map,
                                                         const std::vector<int>         &filament_nozzle_map, bool slots_are_pinned)
    : wxPanel(parent), m_filament_map(filament_map), m_filament_volume_map(filament_volume_map), m_filament_nozzle_map(filament_nozzle_map)
{
    SetName(wxT("FilamentMapMultiNozzlePanel"));
    SetBackgroundColour(BgNormalColor);

    m_filament_map.resize(color.size(), 1);
    const PresetBundle &bundle      = *wxGetApp().preset_bundle;
    const auto          full_config = bundle.full_config();
    // Bambu Studio: with an AMS connected, the AMS-fed nozzle has a box of its own next to the fixed nozzles.
    m_ams_nozzle_idx = multi_nozzle_diameter_mode_enabled(bundle.project_config) ? -1 : rack_ams_nozzle_idx(full_config);
    m_counts = m_ams_nozzle_idx >= 0 ? rack_fixed_nozzle_counts(full_config, m_ams_nozzle_idx) : rack_nozzle_counts(full_config);
    if (m_counts.empty())
        m_counts[nvtStandard] = 0;

    auto *top_sizer = new wxBoxSizer(wxVERTICAL);

    auto *description = new Label(this, _L("We will slice according to this arrangement:"));
    description->Wrap(FromDIP(520));
    top_sizer->Add(description, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    top_sizer->AddSpacer(FromDIP(8));

    // As Bambu Studio (FilamentMapPanel): the title counts the nozzles of the rack, extruder_max_nozzle_count.
    int total = 0;
    if (const auto *count = bundle.printers.get_edited_preset().config.option<ConfigOptionInts>("extruder_max_nozzle_count");
        count != nullptr && !count->values.empty() && count->values.front() > 0)
        total = count->values.front();
    else
        for (const NozzleSlot &slot : bundle.nozzle_inventory.slots(0))
            total += slot.empty() ? 0 : 1;
    auto *title = new Label(this, m_ams_nozzle_idx >= 0 ? get_fixed_nozzle_label(total, m_ams_nozzle_idx) :
                                                         wxString::Format(_L("Nozzle (%d)"), total));
    title->SetFont(Label::Head_13);

    auto *drag_sizer = new wxBoxSizer(wxHORIZONTAL);
    drag_sizer->AddSpacer(FromDIP(15));
    if (m_ams_nozzle_idx >= 0) {
        // The AMS box, titled by its slot as in Bambu Studio, left of the fixed nozzles.
        const ExtruderSlots &slots = bundle.nozzle_inventory.slots(0);
        m_ams_volume_type = slots[m_ams_nozzle_idx].volume_type;
        auto *ams_sizer = new wxBoxSizer(wxVERTICAL);
        auto *ams_title = new Label(this, get_ams_nozzle_label(m_ams_nozzle_idx));
        ams_title->SetFont(Label::Head_13);
        ams_sizer->Add(ams_title, 0, wxALIGN_LEFT);
        ams_sizer->AddSpacer(FromDIP(6));
        m_ams_zone = new DragDropPanel(this, _L("AMS") + " · " + _L(get_nozzle_volume_type_string(m_ams_volume_type)), false);
        m_ams_zone->SetMinSize({FromDIP(160), FromDIP(110)});
        ams_sizer->Add(m_ams_zone, 1, wxEXPAND);
        drag_sizer->Add(ams_sizer, 0, wxEXPAND);
        drag_sizer->AddSpacer(FromDIP(10));
    } else {
        top_sizer->Add(title, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
        top_sizer->AddSpacer(FromDIP(6));
    }
    auto *fixed_sizer = new wxBoxSizer(wxVERTICAL);
    if (m_ams_nozzle_idx >= 0) {
        fixed_sizer->Add(title, 0, wxALIGN_LEFT);
        fixed_sizer->AddSpacer(FromDIP(6));
    }
    auto *zone_sizer = new wxBoxSizer(wxHORIZONTAL);
    for (const auto &[volume_type, count] : m_counts) {
        const wxString label = _L(get_nozzle_volume_type_string(volume_type)) + wxString::Format(" (%d)", count);
        auto          *zone  = new DragDropPanel(this, label, false);
        zone->SetMinSize({FromDIP(160), FromDIP(110)});
        if (!m_zones.empty())
            zone_sizer->AddSpacer(FromDIP(10));
        zone_sizer->Add(zone, 1, wxEXPAND);
        m_zones.push_back({volume_type, zone});
    }
    fixed_sizer->Add(zone_sizer, 1, wxEXPAND);
    drag_sizer->Add(fixed_sizer, 1, wxEXPAND);
    drag_sizer->AddSpacer(FromDIP(15));
    top_sizer->Add(drag_sizer, 0, wxEXPAND);

    for (size_t idx = 0; idx < m_filament_map.size(); ++idx) {
        if (std::find(filament_list.begin(), filament_list.end(), int(idx) + 1) == filament_list.end())
            continue;
        // Bambu Studio: a filament whose nozzle map entry is the AMS slot is in the AMS group.
        if (m_ams_zone != nullptr && (idx >= m_filament_nozzle_map.size() || m_filament_nozzle_map[idx] == m_ams_nozzle_idx)) {
            m_ams_zone->AddColorBlock(Hex2Color(idx < color.size() ? color[idx] : std::string("#FFFFFF")),
                                      idx < type.size() ? type[idx] : std::string(), int(idx) + 1, false);
            continue;
        }
        const int wanted = idx < m_filament_volume_map.size() ? m_filament_volume_map[idx] : int(nvtStandard);
        auto      zone   = std::find_if(m_zones.begin(), m_zones.end(), [wanted](const Zone &z) { return int(z.type) == wanted; });
        if (zone == m_zones.end())
            zone = m_zones.begin();
        zone->panel->AddColorBlock(Hex2Color(idx < color.size() ? color[idx] : std::string("#FFFFFF")),
                                   idx < type.size() ? type[idx] : std::string(), int(idx) + 1, false);
    }

    auto *tips = new Label(this, _L("Tips: You can drag the filaments to reassign them to different nozzles."));
    tips->SetFont(Label::Body_13);
    tips->SetForegroundColour(TextNormalGreyColor);
    tips->Wrap(FromDIP(520));
    top_sizer->AddSpacer(FromDIP(20));
    top_sizer->Add(tips, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));

    m_errors = new Label(this, "");
    m_errors->SetFont(Label::Body_13);
    m_errors->SetForegroundColour(TextErrorColor);
    top_sizer->AddSpacer(FromDIP(10));
    top_sizer->Add(m_errors, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    m_errors->Hide();

    m_timer = new wxTimer(this);
    Bind(wxEVT_TIMER, &FilamentMapMultiNozzlePanel::OnTimer, this);
    Bind(wxEVT_DRAG_DROP_COMPLETED, [this](wxCommandEvent &event) {
        CallAfter([this] { Relayout(); });
        event.Skip();
    });

    if (multi_nozzle_diameter_mode_enabled(full_config)) {
        PrintConfig config;
        config.apply(full_config, true);
        for (int filament : filament_list) {
            if (filament <= 0)
                continue;
            auto slots = compatible_rack_height_slots(config, unsigned(filament));
            if (slots.size() < 2)
                continue;
            auto *row = new wxBoxSizer(wxHORIZONTAL);
            row->Add(new wxStaticText(this, wxID_ANY, wxString::Format(_L("Rack slot for filament %d"), filament)),
                     0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
            auto *choice = new wxChoice(this, wxID_ANY);
            choice->Append(_L("Automatic"));
            int selection = 0;
            for (int slot : slots) {
                const int item = choice->Append(wxString::Format(_L("Slot %d"), slot + 1));
                if (slots_are_pinned && size_t(filament) <= filament_nozzle_map.size() && filament_nozzle_map[filament - 1] == slot)
                    selection = item;
            }
            choice->SetSelection(selection);
            row->Add(choice);
            top_sizer->Add(row, 0, wxALL, FromDIP(3));
            m_slot_choices.push_back({filament, choice, std::move(slots)});
        }
    }
    SetSizer(top_sizer);
    SetMinSize(wxSize(FromDIP(580), -1));
    Layout();
    Fit();
    GUI::wxGetApp().UpdateDarkUIWin(this);
}

FilamentMapMultiNozzlePanel::~FilamentMapMultiNozzlePanel()
{
    m_timer->Stop();
    delete m_timer;
}

std::vector<int> FilamentMapMultiNozzlePanel::GetFilamentMaps() const
{
    // One real extruder: the grouping lives in the volume map alone.
    return std::vector<int>(m_filament_map.size(), 1);
}

std::vector<int> FilamentMapMultiNozzlePanel::GetFilamentVolumeMaps() const
{
    std::vector<int> volume_map = m_filament_volume_map;
    volume_map.resize(m_filament_map.size(), int(m_zones.front().type));
    // A filament the plate does not print has no block; keep it on a flow type the rack has.
    for (int &volume : volume_map)
        if (m_counts.count(NozzleVolumeType(volume)) == 0)
            volume = int(m_zones.front().type);
    for (const Zone &zone : m_zones)
        for (int filament_id : zone.panel->GetAllFilaments())
            if (filament_id >= 1 && filament_id <= int(volume_map.size()))
                volume_map[filament_id - 1] = int(zone.type);
    // Bambu Studio: the filaments of the AMS group take the flow type of the AMS-fed nozzle.
    if (m_ams_zone != nullptr)
        for (int filament_id : m_ams_zone->GetAllFilaments())
            if (filament_id >= 1 && filament_id <= int(volume_map.size()))
                volume_map[filament_id - 1] = int(m_ams_volume_type);
    if (HasPinnedSlot()) {
        const auto &rack = wxGetApp().preset_bundle->nozzle_inventory.slots(0);
        for (const SlotChoice &row : m_slot_choices) {
            const int selected = row.choice->GetSelection();
            if (selected > 0) {
                const size_t slot = size_t(row.slots[size_t(selected - 1)]);
                if (slot < rack.size() && size_t(row.filament) <= volume_map.size())
                    volume_map[row.filament - 1] = int(rack[slot].volume_type);
            }
        }
    }
    return volume_map;
}

bool FilamentMapMultiNozzlePanel::HasPinnedSlot() const
{
    return std::any_of(m_slot_choices.begin(), m_slot_choices.end(),
                       [](const SlotChoice &row) { return row.choice->GetSelection() > 0; });
}

std::vector<int> FilamentMapMultiNozzlePanel::GetFilamentNozzleMaps() const
{
    if (HasPinnedSlot()) {
        std::vector<int> pins(m_filament_map.size(), -1);
        for (const SlotChoice &row : m_slot_choices) {
            const int selected = row.choice->GetSelection();
            if (selected > 0 && size_t(row.filament) <= pins.size())
                pins[row.filament - 1] = row.slots[size_t(selected - 1)];
        }
        return pins;
    }
    if (m_ams_zone == nullptr)
        return {};
    // Bambu Studio (build_multi_nozzle_manual_maps): the AMS group is stored as the AMS slot, the fixed group as the first
    // other slot; the engine picks the fixed nozzle of each filament. A filament the plate does not print keeps its group.
    int total = 0;
    if (const auto *count = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionInts>("extruder_max_nozzle_count");
        count != nullptr && !count->values.empty())
        total = count->values.front();
    int fixed_idx = 0;
    for (int nozzle = 0; nozzle < total; ++nozzle)
        if (nozzle != m_ams_nozzle_idx) {
            fixed_idx = nozzle;
            break;
        }
    std::vector<int> nozzle_map(m_filament_map.size(), m_ams_nozzle_idx);
    for (size_t idx = 0; idx < nozzle_map.size(); ++idx)
        if (idx < m_filament_nozzle_map.size() && m_filament_nozzle_map[idx] != m_ams_nozzle_idx)
            nozzle_map[idx] = fixed_idx;
    for (int filament_id : m_ams_zone->GetAllFilaments())
        if (filament_id >= 1 && filament_id <= int(nozzle_map.size()))
            nozzle_map[filament_id - 1] = m_ams_nozzle_idx;
    for (const Zone &zone : m_zones)
        for (int filament_id : zone.panel->GetAllFilaments())
            if (filament_id >= 1 && filament_id <= int(nozzle_map.size()))
                nozzle_map[filament_id - 1] = fixed_idx;
    return nozzle_map;
}

void FilamentMapMultiNozzlePanel::Relayout()
{
    Layout();
    Fit();
    if (GetParent()) {
        GetParent()->Layout();
        GetParent()->Fit();
    }
}

void FilamentMapMultiNozzlePanel::OnTimer(wxTimerEvent &)
{
    // A zone whose nozzles have all been removed since the dialog opened cannot print its filaments.
    const auto     full_config = wxGetApp().preset_bundle->full_config();
    const auto     counts = m_ams_zone != nullptr ? rack_fixed_nozzle_counts(full_config, m_ams_nozzle_idx) : rack_nozzle_counts(full_config);
    const wxString error  = [&]() -> wxString {
        if (m_ams_zone != nullptr && rack_ams_nozzle_idx(full_config) != m_ams_nozzle_idx && !m_ams_zone->GetAllFilaments().empty())
            return _L("Error: The AMS nozzle is not available, current group result is invalid.");
        for (const Zone &zone : m_zones) {
            const auto it = counts.find(zone.type);
            if ((it == counts.end() || it->second <= 0) && !zone.panel->GetAllFilaments().empty())
                return wxString::Format(_L("Error: No %s nozzle is installed, current group result is invalid."),
                                        _L(get_nozzle_volume_type_string(zone.type)));
        }
        return wxString();
    }();
    const bool valid = error.empty();
    if (valid != m_last_valid || (!valid && m_errors->GetLabel() != error)) {
        m_errors->SetLabel(error);
        m_errors->Wrap(FromDIP(520));
        m_errors->Show(!valid);
        Relayout();
    }
    if (valid != m_last_valid || m_force_validation) {
        wxCommandEvent event(wxEVT_INVALID_MANUAL_MAP);
        event.SetInt(valid);
        ProcessEvent(event);
        m_force_validation = false;
    }
    m_last_valid = valid;
}

bool FilamentMapMultiNozzlePanel::Show(bool show)
{
    m_force_validation = show;
    if (show)
        m_timer->Start(500);
    else
        m_timer->Stop();
    return wxPanel::Show(show);
}

void FilamentMapManualPanel::OnTimer(wxTimerEvent &)
{
    const std::optional<NozzleShortage> shortage = manual_map_nozzle_shortage(nozzle_inventory(*wxGetApp().preset_bundle), m_filament_list,
                                                                              GetFilamentMaps(), GetFilamentVolumeMaps());
    const bool             valid          = !shortage;
    const int              invalid_eid    = shortage ? shortage->extruder : -1;
    const NozzleVolumeType invalid_nozzle = shortage ? shortage->volume_type : NozzleVolumeType::nvtStandard;

    bool update_ui  = m_invalid_id != invalid_eid;
    bool send_event = update_ui || m_force_validation;

    m_invalid_id = invalid_eid;

    if (update_ui) {
        if (valid) {
            m_errors->Hide();
            m_suggestion_panel->Hide();
        } else {
            // [extruder][nozzle volume type]
            static const char* const error_msgs[2][2] = {
                {L("Error: Left extruder has no available Standard nozzle, current group result is invalid."),
                 L("Error: Left extruder has no available High Flow nozzle, current group result is invalid.")},
                {L("Error: Right extruder has no available Standard nozzle, current group result is invalid."),
                 L("Error: Right extruder has no available High Flow nozzle, current group result is invalid.")}};
            m_errors->SetLabel(_(error_msgs[invalid_eid == 0 ? 0 : 1][invalid_nozzle == NozzleVolumeType::nvtStandard ? 0 : 1]));
            // Re-wrap: wrapping only applies to the label text present when Wrap is called,
            // and the label was empty at construction time.
            m_errors->Wrap(FromDIP(520));
            m_errors->Show();
            m_suggestion_panel->Show();
        }
        m_left_panel->Freeze();
        m_right_panel->Freeze();
        m_tips->Freeze();
        m_description->Freeze();
        Layout();
        Fit();
        this->GetParent()->Layout();
        this->GetParent()->Fit();
        m_left_panel->Thaw();
        m_right_panel->Thaw();
        m_tips->Thaw();
        m_description->Thaw();
    }

    if (send_event) {
        wxCommandEvent event(wxEVT_INVALID_MANUAL_MAP);
        event.SetInt(valid);
        ProcessEvent(event);
        m_force_validation = false;
    }
}

void FilamentMapManualPanel::OnSuggestionClicked(wxCommandEvent &event)
{
    wxWindow *current = this;
    while (current && !wxDynamicCast(current, wxDialog)) {
        current = current->GetParent();
    }

    if (current) {
        wxDialog *dlg = wxDynamicCast(current, wxDialog);
        if (dlg) {
            int invalid_eid = m_invalid_id;
            dlg->EndModal(wxID_CANCEL);

            if (invalid_eid >= 0) {
                manuallySetNozzleCount(invalid_eid);
            }
            wxGetApp().plater()->update();
        }
    }
}

std::vector<int> FilamentMapManualPanel::GetFilamentMaps() const
{
    std::vector<int> new_filament_map = m_filament_map;
    std::vector<int> left_filaments   = this->GetLeftFilaments();
    std::vector<int> right_filaments  = this->GetRightFilaments();

    for (int i = 0; i < (int) new_filament_map.size(); ++i) {
        if (std::find(left_filaments.begin(), left_filaments.end(), i + 1) != left_filaments.end()) {
            new_filament_map[i] = 1;
        } else if (std::find(right_filaments.begin(), right_filaments.end(), i + 1) != right_filaments.end()) {
            new_filament_map[i] = 2;
        }
    }
    return new_filament_map;
}

std::vector<int> FilamentMapManualPanel::GetFilamentVolumeMaps() const
{
    std::vector<int> volume_map(m_filament_map.size(), 0);

    std::vector<int> left_filaments                = this->GetLeftFilaments();
    std::vector<int> right_high_flow_filaments     = this->GetRightHighFlowFilaments();
    std::vector<int> right_standard_filaments      = this->GetRightStandardFilaments();
    std::vector<int> right_tpu_high_flow_filaments = this->GetRightTPUHighFlowFilaments();

    auto preset_bundle        = wxGetApp().preset_bundle;
    auto proj_config          = preset_bundle->project_config;
    auto nozzle_volume_values = proj_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
    // The high-flow panel of the right extruder also holds an E3D High Flow nozzle; keep that type
    // instead of writing plain High Flow, which the extruder does not have.
    const int  right_extruder_id      = 1;
    const bool right_e3d_high_flow    = nozzle_volume_values.size() > right_extruder_id &&
                                        nozzle_volume_values[right_extruder_id] == static_cast<int>(NozzleVolumeType::nvtE3DHighFlow);
    const int  right_high_flow_volume = static_cast<int>(right_e3d_high_flow ? NozzleVolumeType::nvtE3DHighFlow : NozzleVolumeType::nvtHighFlow);

    for (int i = 0; i < (int) volume_map.size(); ++i) {
        int filament_id = i + 1;

        if (std::find(left_filaments.begin(), left_filaments.end(), filament_id) != left_filaments.end()) {
            if (nozzle_volume_values.size() > 0) {
                // Orca: never emit the Hybrid marker as a per-filament value; on a Hybrid
                // extruder each filament prints with a concrete flow, defaulting to Standard.
                volume_map[i] = nozzle_volume_values[0] == static_cast<int>(NozzleVolumeType::nvtHybrid) ?
                                    static_cast<int>(NozzleVolumeType::nvtStandard) :
                                    nozzle_volume_values[0];
            }
        }
        else if (std::find(right_high_flow_filaments.begin(), right_high_flow_filaments.end(), filament_id) != right_high_flow_filaments.end()) {
            volume_map[i] = right_high_flow_volume;
        }
        else if (std::find(right_standard_filaments.begin(), right_standard_filaments.end(), filament_id) != right_standard_filaments.end()) {
            volume_map[i] = static_cast<int>(NozzleVolumeType::nvtStandard);
        }
        else if (std::find(right_tpu_high_flow_filaments.begin(), right_tpu_high_flow_filaments.end(), filament_id) != right_tpu_high_flow_filaments.end()) {
            volume_map[i] = nozzle_volume_values.size() > right_extruder_id &&
                            nozzle_volume_values[right_extruder_id] == static_cast<int>(NozzleVolumeType::nvtTPU285) ?
                                static_cast<int>(NozzleVolumeType::nvtTPU285) : static_cast<int>(NozzleVolumeType::nvtTPUHighFlow);
        }
    }

    return volume_map;
}

void FilamentMapManualPanel::SyncPanelHeights()
{
    if (!m_left_panel || !m_right_panel) return;

    auto curr_left  = m_left_panel->GetMinSize();
    auto curr_right = m_right_panel->GetMinSize();

    m_left_panel->SetMinSize(wxSize(FromDIP(260), FromDIP(110)));
    m_right_panel->SetMinSize(wxSize(FromDIP(260), FromDIP(110)));

    m_left_panel->Layout();
    m_left_panel->Fit();
    m_right_panel->Layout();
    m_right_panel->Fit();

    wxSize left_best_size  = m_left_panel->GetBestSize();
    wxSize right_best_size = m_right_panel->GetBestSize();

    int  max_height     = std::max(left_best_size.GetHeight(), right_best_size.GetHeight());
    bool height_changed = curr_left.GetHeight() != max_height || curr_right.GetHeight() != max_height;
    if (!height_changed) {
        if (curr_left.GetHeight() > 0)
            m_left_panel->SetMinSize(curr_left);
        if (curr_right.GetHeight() > 0)
            m_right_panel->SetMinSize(curr_right);
        if (GetParent()) {
            GetParent()->Layout();
            GetParent()->Fit();
        }
        return;
    }

    m_left_panel->SetMinSize(wxSize(FromDIP(260), max_height));
    m_right_panel->SetMinSize(wxSize(FromDIP(260), max_height));

    Layout();
    Fit();

    if (GetParent()) {
        GetParent()->Layout();
        GetParent()->Fit();
    }
}

void FilamentMapManualPanel::OnDragDropCompleted(wxCommandEvent &event)
{
    SyncPanelHeights();
    event.Skip();
}

FilamentMapManualPanel::FilamentMapManualPanel(wxWindow                       *parent,
                                               const std::vector<std::string> &color,
                                               const std::vector<std::string> &type,
                                               const std::vector<int>         &filament_list,
                                               const std::vector<int>         &filament_map,
                                               const std::vector<int>         &filament_volume_map)
    : wxPanel(parent)
    , m_filament_map(filament_map)
    , m_filament_volume_map(filament_volume_map)
    , m_filament_list(filament_list)
    , m_filament_color(color)
    , m_filament_type(type)
{
    SetName(wxT("FilamentMapManualPanel"));
    SetBackgroundColour(BgNormalColor);

    auto top_sizer = new wxBoxSizer(wxVERTICAL);

    m_description = new Label(this, _L("We will slice according to this grouping method:"));
    top_sizer->Add(m_description, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    m_description->Wrap(FromDIP(520));
    top_sizer->AddSpacer(FromDIP(8));

    auto drag_sizer = new wxBoxSizer(wxHORIZONTAL);

    m_left_panel  = new DragDropPanel(this, _L("Left Nozzle"), false);
    m_right_panel = new SeparatedDragDropPanel(this, _L("Right Nozzle"), false);
    m_switch_btn  = new ScalableButton(this, wxID_ANY, "switch_filament_maps");

    UpdateNozzleVolumeType();

    for (size_t idx = 0; idx < m_filament_map.size(); ++idx) {
        auto iter = std::find(m_filament_list.begin(), m_filament_list.end(), idx + 1);
        if (iter == m_filament_list.end()) continue;
        wxColor color = Hex2Color(m_filament_color[idx]);
        std::string type = m_filament_type[idx];
        if (m_filament_map[idx] == 1) {
            m_left_panel->AddColorBlock(color, type, idx + 1);
        } else {
            assert(m_filament_map[idx] == 2);
            bool is_high_flow = (idx < m_filament_volume_map.size()) && (m_filament_volume_map[idx] == static_cast<int>(NozzleVolumeType::nvtHighFlow));
            m_right_panel->AddColorBlock(color, type, idx + 1, is_high_flow);
        }
    }
    m_left_panel->SetMinSize({FromDIP(260), FromDIP(110)});
    m_right_panel->SetMinSize({FromDIP(260), FromDIP(110)});

    drag_sizer->Add(m_left_panel, 1, wxEXPAND);
    drag_sizer->Add(m_switch_btn, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(8));
    drag_sizer->Add(m_right_panel, 1, wxEXPAND);

    top_sizer->Add(drag_sizer, 0, wxEXPAND);

    m_tips = new Label(this, _L("Tip: You can drag the filaments to reassign them to different nozzles."));
    m_tips->SetFont(Label::Body_14);
    m_tips->SetForegroundColour(TextNormalGreyColor);
    m_tips->Wrap(FromDIP(520));
    top_sizer->AddSpacer(FromDIP(20));
    top_sizer->Add(m_tips, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));

    m_errors = new Label(this, "");
    m_errors->SetFont(Label::Body_13);
    m_errors->SetForegroundColour(TextErrorColor);
    m_errors->Wrap(FromDIP(520));
    top_sizer->AddSpacer(FromDIP(10));
    top_sizer->Add(m_errors, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));

    m_errors->Hide();

    m_suggestion_panel = new wxPanel(this, wxID_ANY);
    m_suggestion_panel->SetBackgroundColour(*wxWHITE);
    auto suggestion_sizer = new wxBoxSizer(wxHORIZONTAL);
    auto suggestion_text  = new Label(m_suggestion_panel, _L("Please adjust your grouping or click "));
    suggestion_text->SetFont(Label::Body_13);
    suggestion_text->SetForegroundColour(TextErrorColor);
    suggestion_text->SetBackgroundColour(*wxWHITE);
    auto suggestion_btn   = new ScalableButton(m_suggestion_panel, wxID_ANY, "edit", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, true, 14);
    suggestion_btn->SetBackgroundColour(*wxWHITE);
    auto suggestion_text2 = new Label(m_suggestion_panel, _L(" to set nozzle count"));
    suggestion_text2->SetFont(Label::Body_13);
    suggestion_text2->SetForegroundColour(TextErrorColor);
    suggestion_text2->SetBackgroundColour(*wxWHITE);
    suggestion_sizer->Add(suggestion_text, 0, wxALIGN_CENTER_VERTICAL);
    suggestion_sizer->Add(suggestion_btn, 0, wxALIGN_CENTER_VERTICAL);
    suggestion_sizer->Add(suggestion_text2, 0, wxALIGN_CENTER_VERTICAL);
    m_suggestion_panel->SetSizer(suggestion_sizer);
    top_sizer->Add(m_suggestion_panel, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
    m_suggestion_panel->Hide();
    suggestion_btn->Bind(wxEVT_BUTTON, &FilamentMapManualPanel::OnSuggestionClicked, this);

    // Multi-nozzle: give the user a reachable way to declare, per extruder, how many
    // physical nozzles of each volume type a multi-nozzle extruder carries. This is the
    // fallback "manual" producer of the extruder_nozzle_stats config (the full device nozzle-rack
    // auto-sync is deferred). Gated on the edited printer preset having an extruder with
    // extruder_max_nozzle_count > 1, so the trigger is not even created for any single-nozzle or
    // dual-extruder ({1,1}, H2D) printer - zero UI change for every existing profile.
    if (printer_has_multi_nozzle_extruder()) {
        auto *max_nozzle_counts_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
        auto *set_count_link = new Label(this, _L("Set the physical nozzle count..."));
        set_count_link->SetFont(Label::Body_14);
        set_count_link->SetForegroundColour(BorderSelectedColor);
        set_count_link->SetCursor(wxCursor(wxCURSOR_HAND));
        top_sizer->AddSpacer(FromDIP(8));
        top_sizer->Add(set_count_link, 0, wxALIGN_LEFT | wxLEFT, FromDIP(15));
        const std::vector<int> max_counts = max_nozzle_counts_opt->values;
        set_count_link->Bind(wxEVT_LEFT_DOWN, [max_counts](wxMouseEvent &evt) {
            for (int extruder_id = 0; extruder_id < (int) max_counts.size(); ++extruder_id) {
                if (max_counts[extruder_id] > 1 && max_counts[extruder_id] != ConfigOptionIntsNullable::nil_value())
                    GUI::manuallySetNozzleCount(extruder_id);
            }
            evt.Skip();
        });
    }

    m_timer = new wxTimer(this);
    Bind(wxEVT_TIMER, &FilamentMapManualPanel::OnTimer, this);
    Bind(wxEVT_DRAG_DROP_COMPLETED, &FilamentMapManualPanel::OnDragDropCompleted, this);

    m_switch_btn->Bind(wxEVT_BUTTON, &FilamentMapManualPanel::OnSwitchFilament, this);

    SetSizer(top_sizer);
    SetMinSize(wxSize(FromDIP(580), -1));
    Layout();
    Fit();
    GUI::wxGetApp().UpdateDarkUIWin(this);
}

void FilamentMapManualPanel::UpdateNozzleVolumeType()
{
    auto check_separation = []() {
        auto preset_bundle        = wxGetApp().preset_bundle;
        auto nozzle_volume_values = preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values;
        if (nozzle_volume_values.size() <= 1)
            return false;

        return nozzle_volume_values[1] == static_cast<int>(NozzleVolumeType::nvtHybrid);
    };
    bool should_separate = check_separation();
    m_right_panel->SetUseSeparation(should_separate);

    UpdateNozzleCountDisplay();

    Layout();
    Fit();
}

void FilamentMapManualPanel::UpdateNozzleCountDisplay()
{
    auto preset_bundle = wxGetApp().preset_bundle;

    // Orca: nozzle counts are only tracked (and only meaningful) for multi-nozzle extruders;
    // plain dual-extruder printers keep their unadorned zone titles.
    if (!printer_has_multi_nozzle_extruder()) {
        m_left_panel->UpdateLabel(_L("Left Nozzle"));
        m_right_panel->UpdateLabel(_L("Right Nozzle"));
        return;
    }

    // Format the count suffix separately so a translation containing '%' cannot
    // corrupt the wxString::Format output.
    int      left_count = getExtruderNozzleCountTotal(preset_bundle, 0);
    wxString left_title = _L("Left Nozzle") + wxString::Format("(%d)", left_count);
    m_left_panel->UpdateLabel(left_title);

    if (m_right_panel->IsUseSeparation()) {
        int      standard_count = getExtruderNozzleCount(preset_bundle, 1, NozzleVolumeType::nvtStandard);
        int      highflow_count = getExtruderNozzleCount(preset_bundle, 1, NozzleVolumeType::nvtHighFlow);
        // TRN Nozzle counts: Std = standard flow, HF = high flow
        wxString right_title    = _L("Right Nozzle") + wxString::Format(_L("(Std: %d, HF: %d)"), standard_count, highflow_count);
        m_right_panel->UpdateLabel(right_title);
    } else {
        int      right_count = getExtruderNozzleCountTotal(preset_bundle, 1);
        wxString right_title = _L("Right Nozzle") + wxString::Format("(%d)", right_count);
        m_right_panel->UpdateLabel(right_title);
    }
}

FilamentMapManualPanel::~FilamentMapManualPanel()
{
    m_timer->Stop();
    delete m_timer;
}

void FilamentMapManualPanel::OnSwitchFilament(wxCommandEvent &)
{
    auto left_blocks  = m_left_panel->get_filament_blocks();
    auto right_blocks = m_right_panel->get_filament_blocks();

    for (auto &block : left_blocks) {
        m_right_panel->AddColorBlock(block->GetColor(), block->GetType(), block->GetFilamentId(), false, false);
        m_left_panel->RemoveColorBlock(block, false);
    }

    for (auto &block : right_blocks) {
        m_left_panel->AddColorBlock(block->GetColor(), block->GetType(), block->GetFilamentId(), false);
        m_right_panel->RemoveColorBlock(block, false);
    }
    this->GetParent()->Layout();
    this->GetParent()->Fit();

    if (m_right_panel->IsUseSeparation()) {
        m_left_panel->Layout();
        m_left_panel->Fit();
        m_right_panel->Layout();
        m_right_panel->Fit();
        SyncPanelHeights();
    }
}

bool FilamentMapManualPanel::Show(bool show)
{
    m_force_validation = show;
    if (show) {
        m_timer->Start(500);
        SyncPanelHeights();
    } else {
        m_timer->Stop();
    }

    return wxPanel::Show(show);
}

GUI::FilamentMapBtnPanel::FilamentMapBtnPanel(wxWindow *parent, const wxString &label, const wxString &detail, const std::string &icon) : wxPanel(parent)
{
    SetBackgroundColour(*wxWHITE);
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_hover = false;

    const int horizontal_margin = FromDIP(12);

    auto sizer = new wxBoxSizer(wxVERTICAL);

    icon_enabled = create_scaled_bitmap(icon, nullptr, 20);
    icon_disabled = create_scaled_bitmap(icon + "_disabled", nullptr, 20);

    m_btn    = new wxBitmapButton(this, wxID_ANY, icon_enabled, wxDefaultPosition, wxDefaultSize, wxNO_BORDER);
    m_btn->SetBackgroundStyle(wxBG_STYLE_PAINT);

    auto icon_sizer = new wxBoxSizer(wxVERTICAL);
    icon_sizer->Add(m_btn  , 0, wxLEFT, horizontal_margin);

    m_label = new wxStaticText(this, wxID_ANY, label);
    m_label->SetFont(Label::Head_14);
    m_label->SetForegroundColour(TextNormalBlackColor);

    auto label_sizer = new wxBoxSizer(wxVERTICAL);
    label_sizer->Add(m_label, 0, wxLEFT, horizontal_margin);

    m_disable_tip = new Label(this, _L("(Sync with printer)"));
    m_disable_tip->SetFont(Label::Body_12);
    label_sizer->AddSpacer(FromDIP(2));
    label_sizer->Add(m_disable_tip, 0, wxLEFT, horizontal_margin);

    sizer->AddSpacer(FromDIP(15));
    sizer->Add(icon_sizer, 0, wxEXPAND);
    sizer->AddSpacer(FromDIP(10));
    sizer->Add(label_sizer, 0, wxEXPAND);
    sizer->AddSpacer(FromDIP(6));

    auto detail_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_detail          = new Label(this, detail);
    m_detail->SetFont(Label::Body_12);
    m_detail->SetForegroundColour(TextNormalGreyColor);
    m_detail->Wrap(FromDIP(180));

    detail_sizer->AddStretchSpacer();
    detail_sizer->Add(m_detail, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, horizontal_margin);
    detail_sizer->AddStretchSpacer();

    sizer->Add(detail_sizer, 0, wxEXPAND);
    sizer->AddSpacer(FromDIP(10));

    SetSizer(sizer);
    Layout();
    Fit();

    GUI::wxGetApp().UpdateDarkUIWin(this);

    auto forward_click_to_parent = [this](wxMouseEvent &event) {
        wxCommandEvent click_event(wxEVT_LEFT_DOWN, GetId());
        click_event.SetEventObject(this);
        this->ProcessEvent(click_event);
    };

    m_btn->Bind(wxEVT_LEFT_DOWN, forward_click_to_parent);
    m_label->Bind(wxEVT_LEFT_DOWN, forward_click_to_parent);
    m_detail->Bind(wxEVT_LEFT_DOWN, forward_click_to_parent);

    Bind(wxEVT_PAINT, &FilamentMapBtnPanel::OnPaint, this);
    Bind(wxEVT_ENTER_WINDOW, &FilamentMapBtnPanel::OnEnterWindow, this);
    Bind(wxEVT_LEAVE_WINDOW, &FilamentMapBtnPanel::OnLeaveWindow, this);
}

void FilamentMapBtnPanel::OnPaint(wxPaintEvent &event)
{
    wxAutoBufferedPaintDC dc(this);
    wxGraphicsContext    *gc = wxGraphicsContext::Create(dc);

    if (gc) {
        dc.Clear();
        wxRect rect = GetClientRect();
        gc->SetBrush(wxTransparentColour);
        gc->DrawRoundedRectangle(0, 0, rect.width, rect.height, 0);
        wxColour bg_color = m_selected ? BgSelectColor : BgNormalColor;

        wxColour border_color = m_hover || m_selected ? BorderSelectedColor : BorderNormalColor;

        bg_color     = StateColor::darkModeColorFor(bg_color);
        border_color = StateColor::darkModeColorFor(border_color);
        gc->SetBrush(wxBrush(bg_color));
        gc->SetPen(wxPen(border_color, 1));
        gc->DrawRoundedRectangle(1, 1, rect.width - 2, rect.height - 2, 8);
        delete gc;
    }
}

void FilamentMapBtnPanel::UpdateStatus()
{
    if (m_selected) {
        m_btn->SetBackgroundColour(BgSelectColor);
        m_label->SetBackgroundColour(BgSelectColor);
        m_detail->SetBackgroundColour(BgSelectColor);
        m_disable_tip->SetBackgroundColour(BgSelectColor);
    }
    else {
        m_btn->SetBackgroundColour(BgNormalColor);
        m_label->SetBackgroundColour(BgNormalColor);
        m_detail->SetBackgroundColour(BgNormalColor);
        m_disable_tip->SetBackgroundColour(BgNormalColor);
    }
    if (!m_enabled) {
        m_disable_tip->SetLabel(_L("(Sync with printer)"));
        m_disable_tip->SetForegroundColour(TextDisableColor);
        m_btn->SetBitmap(icon_disabled);
        m_btn->SetForegroundColour(BgDisableColor);
        m_label->SetForegroundColour(TextDisableColor);
        m_detail->SetForegroundColour(TextDisableColor);
    }
    else {
        m_disable_tip->SetLabel("");
        m_disable_tip->SetForegroundColour(TextNormalBlackColor);
        m_btn->SetBitmap(icon_enabled);
        m_btn->SetForegroundColour(BgNormalColor);
        m_label->SetForegroundColour(TextNormalBlackColor);
        m_detail->SetForegroundColour(TextNormalGreyColor);
    }
    GUI::wxGetApp().UpdateDarkUIWin(this);
}

void FilamentMapBtnPanel::OnEnterWindow(wxMouseEvent &event)
{
    if (!m_hover && m_enabled) {
        m_hover = true;
        UpdateStatus();
        Refresh();
        event.Skip();
    }
}

void FilamentMapBtnPanel::OnLeaveWindow(wxMouseEvent &event)
{
    if (m_hover) {
        wxPoint pos = this->ScreenToClient(wxGetMousePosition());
        if (this->GetClientRect().Contains(pos)) return;
        m_hover = false;
        UpdateStatus();
        Refresh();
        event.Skip();
    }
}

bool FilamentMapBtnPanel::Enable(bool enable)
{
    m_enabled = enable;
    UpdateStatus();
    Refresh();
    return true;
}

void FilamentMapBtnPanel::Select(bool selected)
{
    m_selected = selected;
    UpdateStatus();
    Refresh();
}

bool GUI::FilamentMapBtnPanel::Show(bool show)
{
    m_btn->Show(show);
    m_label->Show(show);
    m_detail->Show(show);
    return wxPanel::Show(show);
}

FilamentMapAutoPanel::FilamentMapAutoPanel(wxWindow *parent, FilamentMapMode mode, bool machine_synced) : wxPanel(parent)
{
    // A hotend rack has no left and right nozzle; it uses the wording of Bambu Studio's Slice button popup.
    const auto full_config = wxGetApp().preset_bundle->full_config();
    const bool rack        = is_rack_printer(full_config);
    const wxString AutoForFlushDetail = rack ?
        _L("Automatically and intelligently assigns filaments to minimize filament time consumption") :
        _L("Generates filament grouping for the left and right nozzles based on the most filament-saving principles to minimize waste.");

    const wxString AutoForMatchDetail = rack ?
        (rack_ams_nozzle_idx(full_config) < 0 ?
             _L("Intelligently assigns filaments based on the filaments currently loaded in the printer's nozzles") :
             _L("Intelligently assigns filaments based on the filaments currently installed in the printer's AMS")) :
        _L("Generates filament grouping for the left and right nozzles based on the printer's actual filament status, reducing the need for manual filament adjustment.");

    auto                  sizer              = new wxBoxSizer(wxHORIZONTAL);
    m_flush_panel                            = new FilamentMapBtnPanel(this, _L("Filament-Saving Mode"), AutoForFlushDetail, "flush_mode_panel_icon");
    m_match_panel                            = new FilamentMapBtnPanel(this, _L("Convenience Mode"), AutoForMatchDetail, "match_mode_panel_icon");

    if (!machine_synced) m_match_panel->Enable(false);

    sizer->AddStretchSpacer();
    sizer->Add(m_flush_panel, 1, wxEXPAND);
    sizer->AddSpacer(FromDIP(12));
    sizer->Add(m_match_panel, 1, wxEXPAND);
    sizer->AddStretchSpacer();

    m_flush_panel->Bind(wxEVT_LEFT_DOWN, [this](auto& event) {
        if (m_flush_panel->IsEnabled()) {
            this->OnModeSwitch(FilamentMapMode::fmmAutoForFlush);
        }
    });

    m_match_panel->Bind(wxEVT_LEFT_DOWN, [this](auto &event) {
        if (m_match_panel->IsEnabled()) {
            this->OnModeSwitch(FilamentMapMode::fmmAutoForMatch);
        }
    });

    m_mode = mode;
    UpdateStatus();

    SetSizerAndFit(sizer);
    Layout();
    GUI::wxGetApp().UpdateDarkUIWin(this);
}
bool FilamentMapAutoPanel::Show(bool show)
{
    m_flush_panel->Show(show);
    m_match_panel->Show(show);
    return wxPanel::Show(show);
}

void FilamentMapAutoPanel::UpdateStatus()
{
    if (m_mode == fmmAutoForFlush) {
        m_flush_panel->Select(true);
        m_match_panel->Select(false);
    } else {
        m_flush_panel->Select(false);
        m_match_panel->Select(true);
    }
}

void FilamentMapAutoPanel::OnModeSwitch(FilamentMapMode mode)
{
    m_mode = mode;
    UpdateStatus();
}

FilamentMapDefaultPanel::FilamentMapDefaultPanel(wxWindow *parent) : wxPanel(parent)
{
    auto sizer = new wxBoxSizer(wxHORIZONTAL);

    m_label = new Label(this, _L("The filament grouping method for the current plate is determined by the dropdown option at the slicing plate button."));
    m_label->SetFont(Label::Body_14);
    m_label->SetBackgroundColour(*wxWHITE);
    m_label->Wrap(FromDIP(500));

    sizer->AddStretchSpacer();
    sizer->Add(m_label, 1, wxEXPAND);
    sizer->AddStretchSpacer();

    SetSizerAndFit(sizer);
    Layout();
    GUI::wxGetApp().UpdateDarkUIWin(this);
}

bool FilamentMapDefaultPanel::Show(bool show)
{
    m_label->Show(show);
    return wxPanel::Show(show);
}

}} // namespace Slic3r::GUI
