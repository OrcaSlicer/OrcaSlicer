
#ifndef FILAMENT_MAP_PANEL_HPP
#define FILAMENT_MAP_PANEL_HPP

#include "GUI.hpp"
#include "DragDropPanel.hpp"
#include "wxExtensions.hpp"
#include "Widgets/Label.hpp"
#include <libslic3r/Config.hpp>
#include <wx/choice.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <map>
#include <set>
#include <optional>
#include <vector>
#include <string>
#include <wx/timer.h>
#include <wx/string.h>
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {
class PresetBundle;

namespace GUI {
class PartPlate;

// The nozzles a printer's extruders carry, per extruder: the most nozzles it can hold (the printer's
// extruder_max_nozzle_count), its nozzle volume type (the project's nozzle_volume_type) and how many nozzles of each
// volume type it has (the printer's extruder_nozzle_stats, none of a type it lacks).
struct NozzleInventory
{
    std::vector<int>                             max_nozzle_counts;
    std::vector<int>                             volume_types;
    std::vector<std::map<NozzleVolumeType, int>> nozzle_counts;
};

// The inventory of the printer being edited and the project.
NozzleInventory nozzle_inventory(const PresetBundle& preset_bundle);

// Whether the filament map of the selected printer decides which tool or nozzle prints each filament, the question the
// slicing asks. Reads the selected printer, since a print has the previous printer's settings until its next apply().
bool selected_printer_assigns_tools();
// The lanes an empty lane_feeds stands for on the selected printer, from default_lane_feeds().
std::vector<LaneFeed> selected_printer_default_lane_feeds();
// Whether the slicer or the user can choose the tool of each filament on the selected printer: its map assigns tools, and
// its lanes do not already fix them (lane_feeds).
bool selected_printer_groups_filaments();
// Whether the selected printer's one tool takes hotends from a rack, read from the printer preset alone, so that the
// plate icons can ask on every frame.
bool selected_printer_has_one_tool_rack();
// The hotends of a rack, in the order of the nozzle list a filament_nozzle_map indexes, with how many filaments each
// can hold in one print. That counts the units a linked printer of the selected model reports bound to it. A hotend of
// another size than the printer's counts as not installed, unless the project prints with several sizes.
struct RackHotends
{
    std::vector<MultiNozzleUtils::NozzleInfo> hotends;
    std::vector<int>                          capacities;
    // Whether each hotend has a lane of its own, so that the capacities are a limit. Otherwise they only spread the
    // filaments of a new map.
    bool                                      one_lane_per_hotend = false;
    // The nozzle size each filament of the project is sliced for.
    std::vector<std::string>                  filament_diameters;
};
// The selected printer's rack, empty when its one tool has no rack. It builds the full config, so not for every frame.
RackHotends selected_printer_rack_hotends();
// Whether the selected printer gets the filament grouping popup, the filament map dialog, the links that open it and the
// plate's filament map icon: it groups filaments, and the dialog has a zone for each of its two tools or each hotend of
// its rack.
bool selected_printer_shows_filament_map();
// A custom map per rack hotend for a plate, both maps by filament, and why the plate cannot print with it, empty when it
// can. Only for a selected printer whose one tool has a rack.
struct CustomRackMap
{
    std::vector<int> nozzle_map;
    std::vector<int> volume_map;
    wxString         error;
};
// nozzle_map with each filament that cannot stay on its hotend moved, as place_filaments_on_rack() does.
CustomRackMap custom_rack_map(const PartPlate &plate, std::vector<int> nozzle_map, bool keep_full);
// The map that the dialog's Custom page starts with.
CustomRackMap new_custom_rack_map(const PartPlate &plate);
void          set_custom_rack_map(PartPlate &plate, const CustomRackMap &map);
// Moves the filaments of a plate with a custom rack map off the hotends that the selected printer's rack no longer has or
// that they cannot print with. Returns whether a filament the plate prints with moved. Leaves a map that cannot be made
// to fit alone; custom_rack_map_error() tells why.
bool     fit_custom_rack_map(PartPlate &plate);
wxString custom_rack_map_error(const PartPlate &plate);
// The mode a custom map is stored with: per rack hotend on a one-tool rack, per tool otherwise.
FilamentMapMode selected_printer_custom_map_mode();

// An extruder (0-based) that a manual filament grouping gives filaments and that has no nozzle of the volume type
// they need.
struct NozzleShortage
{
    int              extruder    = -1;
    NozzleVolumeType volume_type = nvtStandard;
};

// The check the filament grouping dialog's Custom page makes before its OK can be pressed: the first extruder that
// `filament_map` (the 1-based extruder of each filament) gives one of `filaments` (the 1-based filaments the plate
// prints) and that has no nozzle of the volume type it needs. That type is the extruder's own, or on a Hybrid extruder
// each of the types `filament_volume_map` gives its filaments (Standard checked before High Flow). None on a printer
// with no multi-nozzle extruder.
std::optional<NozzleShortage> manual_map_nozzle_shortage(const NozzleInventory&  inventory,
                                                         const std::vector<int>& filaments,
                                                         const std::vector<int>& filament_map,
                                                         const std::vector<int>& filament_volume_map);

// ---- Single-extruder hotend rack (Bambu Lab P3C), after Bambu Studio's FilamentMapPanel.cpp ----
// Whether `config` describes a printer with one extruder and a rack of hotends.
bool is_rack_printer(const ConfigBase& config);
// The rack slot the AMS feeds (Studio's ams_nozzle_idx, slot 1), or -1 when no AMS is configured or that slot is
// empty (Studio: rack_ams_nozzle_idx).
int rack_ams_nozzle_idx(const ConfigBase& config);
// Whether the printer offers no filament grouping choice at all, so neither the Slice button popup, the plate's
// grouping icon nor the grouping dialog are shown (Studio: should_skip_filament_grouping). Only rack printers are
// ever skipped; every other printer keeps Orca's own rules.
bool should_skip_filament_grouping(const ConfigBase& config);
// Whether the grouping dialog offers its Custom page (Studio: can_customize_filament_grouping). On a rack this
// needs installed nozzles of at least two flow types at the active diameter.
bool can_customize_filament_grouping(const ConfigBase& config);
// Cheap per-frame forms for the plate toolbar, read from the edited printer preset and the project: whether the
// printer is a rack, and whether its plates show the grouping icon (a rack that does not skip grouping).
bool edited_printer_is_rack();
bool rack_filament_grouping_shown();
// The automatic grouping modes a rack printer offers (Studio: get_single_ext_multi_nozzle_auto_modes).
std::vector<FilamentMapMode> get_single_ext_multi_nozzle_auto_modes(const ConfigBase& config);

// Fired by the manual panel's validation timer: the event int is 1 when the current manual
// grouping is printable with the installed nozzles, 0 when some zone has no matching nozzle.
wxDECLARE_EVENT(wxEVT_INVALID_MANUAL_MAP, wxCommandEvent);

// The Custom page on a printer whose one tool takes hotends from a rack: a zone for each installed hotend. Each
// filament's hotend is its index in the rack's nozzle list, as filament_nozzle_map stores it. plate_filaments holds the
// 1-based filaments of each plate the map is for, each checked on its own; empty for one plate that prints filament_list.
// is_custom_map tells a map the user made from one an automatic mode left.
class FilamentMapRackPanel : public wxPanel
{
public:
    FilamentMapRackPanel(wxWindow                       *parent,
                         const std::vector<std::string> &color,
                         const std::vector<std::string> &type,
                         const std::vector<int>         &filament_list,
                         const std::vector<int>         &filament_nozzle_map,
                         const std::vector<int>         &filament_volume_map,
                         const RackHotends              &rack,
                         const std::vector<std::vector<int>> &plate_filaments,
                         bool                            is_custom_map);

    // Every filament prints on the one tool.
    std::vector<int> GetFilamentMaps() const;
    std::vector<int> GetFilamentNozzleMaps() const;
    // The flow type of each filament's hotend.
    std::vector<int> GetFilamentVolumeMaps() const;

    bool Show(bool show = true) override;

private:
    // Whether a hotend is installed at this index of the nozzle list.
    bool installed(int hotend) const;
    // Why the map cannot be sliced, empty when it can.
    wxString MapError() const;
    // Shows the map's error and tells the dialog, through wxEVT_INVALID_MANUAL_MAP, whether OK may close it.
    void CheckMap();

    RackHotends m_rack;
    // The zone of each hotend in the rack, null for a position with no hotend.
    std::vector<DragDropPanel *>              m_zones;
    std::vector<int>                          m_filament_nozzle_map;
    std::vector<int>                          m_filament_volume_map;
    // The 0-based filaments of each plate the map is for.
    std::vector<std::vector<unsigned int>>    m_prints;
    std::map<int, std::set<NozzleVolumeType>> m_unprintable_flow;
    Label                                    *m_errors{nullptr};
};

class FilamentMapManualPanel : public wxPanel
{
public:
    FilamentMapManualPanel(wxWindow                       *parent,
                           const std::vector<std::string> &color,
                           const std::vector<std::string> &type,
                           const std::vector<int>         &filament_list,
                           const std::vector<int>         &filament_map,
                           const std::vector<int>         &filament_volume_map);
    ~FilamentMapManualPanel();

    std::vector<int> GetFilamentMaps() const;
    std::vector<int> GetFilamentVolumeMaps() const;
    std::vector<int> GetLeftFilaments() const { return m_left_panel->GetAllFilaments(); }
    std::vector<int> GetRightFilaments() const { return m_right_panel->GetAllFilaments(); }

    std::vector<int> GetRightHighFlowFilaments() const { return m_right_panel->GetHighFlowFilaments(); }
    std::vector<int> GetRightStandardFilaments() const { return m_right_panel->GetStandardFilaments(); }
    std::vector<int> GetRightTPUHighFlowFilaments() const { return m_right_panel->GetTPUHighFlowFilaments(); }
    void UpdateNozzleVolumeType();
    void UpdateNozzleCountDisplay();

    bool Show(bool show = true) override;

private:
    void OnTimer(wxTimerEvent &evt);
    void OnSwitchFilament(wxCommandEvent &);
    void SyncPanelHeights();
    void OnDragDropCompleted(wxCommandEvent &evt);
    void OnSuggestionClicked(wxCommandEvent &event);

    DragDropPanel          *m_left_panel;
    SeparatedDragDropPanel *m_right_panel;

    Label   *m_description;
    Label   *m_tips;
    Label   *m_errors;
    wxPanel *m_suggestion_panel;

    ScalableButton *m_switch_btn;

    std::vector<int>         m_filament_map;
    std::vector<int>         m_filament_volume_map;
    std::vector<int>         m_filament_list;
    std::vector<std::string> m_filament_color;
    std::vector<std::string> m_filament_type;

    wxTimer *m_timer;
    int      m_invalid_id{-1};
    bool     m_force_validation{false};
};

// The Custom page of the grouping dialog on a rack printer (Studio: FilamentMapMultiNozzlePanel, "Set filament
// placement"): one drop zone per nozzle flow type installed at the active diameter. Every filament stays on
// extruder 1; the zone gives its entry of filament_volume_map.
class FilamentMapMultiNozzlePanel : public wxPanel
{
public:
    FilamentMapMultiNozzlePanel(wxWindow                       *parent,
                                const std::vector<std::string> &color,
                                const std::vector<std::string> &type,
                                const std::vector<int>         &filament_list,
                                const std::vector<int>         &filament_map,
                                const std::vector<int>         &filament_volume_map,
                                const std::vector<int>         &filament_nozzle_map = {}, bool slots_are_pinned = false);
    ~FilamentMapMultiNozzlePanel();

    std::vector<int> GetFilamentMaps() const;
    std::vector<int> GetFilamentVolumeMaps() const;
    // The AMS group as filament_nozzle_map, as Bambu Studio stores it; empty without an AMS box.
    std::vector<int> GetFilamentNozzleMaps() const;
    bool HasPinnedSlot() const;
    bool Show(bool show = true) override;

private:
    void OnTimer(wxTimerEvent &evt);
    void Relayout();
    struct SlotChoice {
        int filament;
        wxChoice *choice;
        std::vector<int> slots;
    };
    std::vector<SlotChoice> m_slot_choices;

    struct Zone
    {
        NozzleVolumeType type;
        DragDropPanel   *panel;
    };
    std::vector<Zone>                       m_zones;
    std::map<NozzleVolumeType, int>         m_counts;
    Label                                  *m_errors{nullptr};
    std::vector<int>                        m_filament_map;
    std::vector<int>                        m_filament_volume_map;
    std::vector<int>                        m_filament_nozzle_map;
    // The AMS box of Bambu Studio: the rack slot of the AMS-fed nozzle, its flow type and its drop zone.
    int                                     m_ams_nozzle_idx{-1};
    NozzleVolumeType                        m_ams_volume_type{nvtStandard};
    DragDropPanel                          *m_ams_zone{nullptr};
    wxTimer                                *m_timer{nullptr};
    bool                                    m_force_validation{false};
    bool                                    m_last_valid{true};
};

class FilamentMapBtnPanel : public wxPanel
{
public:
    FilamentMapBtnPanel(wxWindow *parent, const wxString &label, const wxString &detail, const std::string &icon_path);
    bool Show(bool show = true) override;
    void Select(bool selected);
    bool Enable(bool enable) override;
    bool IsEnabled() const { return m_enabled; }
protected:
    void OnPaint(wxPaintEvent &event);
private:
    void OnEnterWindow(wxMouseEvent &event);
    void OnLeaveWindow(wxMouseEvent &evnet);

    void UpdateStatus();

    wxBitmap icon_enabled;
    wxBitmap icon_disabled;

    wxBitmapButton *m_btn;
    wxStaticText   *m_label;
    Label          *m_disable_tip;
    Label          *m_detail;
    std::string     m_icon_path;
    bool            m_enabled{ true };
    bool            m_hover{false};
    bool            m_selected{false};
};

class FilamentMapAutoPanel : public wxPanel
{
public:
    FilamentMapAutoPanel(wxWindow *parent, FilamentMapMode mode, bool machine_synced);
    bool Show(bool show = true) override;
    FilamentMapMode GetMode() const { return m_mode; }

private:
    void OnModeSwitch(FilamentMapMode mode);
    void UpdateStatus();

    FilamentMapBtnPanel *m_flush_panel;
    FilamentMapBtnPanel *m_match_panel;
    FilamentMapMode      m_mode;
};

class FilamentMapDefaultPanel : public wxPanel
{
public:
    FilamentMapDefaultPanel(wxWindow *parent);
    bool Show(bool show = true) override;

private:
    Label *m_label;
};
} // namespace GUI
} // namespace Slic3r

#endif