#include "FilamentMapPanel.hpp"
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

// The settings answer for the selected printer at once; a report only reaches the print, which has the
// previous printer's until its next apply().
static bool selected_printer_takes_mapping()
{
    const PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    if (preset_bundle != nullptr && takes_filament_mapping(preset_bundle->printers.get_edited_preset().config))
        return true;
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return false;
    const Print &print = plater->get_partplate_list().get_current_fff_print();
    return print.reports_capabilities() && print.takes_filament_mapping();
}

bool selected_printer_assigns_tools()
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr &&
           filament_map_assigns_tools(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), selected_printer_takes_mapping());
}

std::vector<LaneFeed> selected_printer_default_lane_feeds()
{
    PresetBundle &preset_bundle = *wxGetApp().preset_bundle;
    return default_lane_feeds(preset_bundle.printers.get_edited_preset().config, groups_filaments_onto_nozzles(preset_bundle), selected_printer_takes_mapping());
}

bool selected_printer_groups_filaments()
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    return preset_bundle != nullptr &&
           groups_filaments(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), selected_printer_takes_mapping());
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
    if (plate.get_filament_nozzle_maps().empty())
        return new_custom_rack_map(plate);
    return custom_rack_map(plate, plate.get_filament_nozzle_maps(), true);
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
           shows_filament_map(preset_bundle->printers.get_edited_preset().config, groups_filaments_onto_nozzles(*preset_bundle), selected_printer_takes_mapping());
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
            volume_map[i] = static_cast<int>(NozzleVolumeType::nvtTPUHighFlow);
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
    const wxString AutoForFlushDetail = _L("Generates filament grouping for the left and right nozzles based on the most filament-saving principles to minimize waste.");

    const wxString AutoForMatchDetail = _L("Generates filament grouping for the left and right nozzles based on the printer's actual filament status, reducing the need for manual filament adjustment.");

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
