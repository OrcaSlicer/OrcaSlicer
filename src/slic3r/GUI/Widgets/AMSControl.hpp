#ifndef slic3r_GUI_AMXCONTROL_hpp_
#define slic3r_GUI_AMXCONTROL_hpp_

#include "../wxExtensions.hpp"
#include "StaticBox.hpp"
#include "Button.hpp"
#include "AMSItem.hpp"
#include "../DeviceManager.hpp"
#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/AmsMappingPopup.hpp"
#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include <string>
#include <map>
#include <vector>
#include <utility>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/scrolbar.h>
#include "slic3r/GUI/Widgets/Label.hpp"
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/simplebook.h>
#include <wx/hyperlink.h>
#include <wx/animate.h>
#include <wx/dynarray.h>
#include <tuple>
#include <wx/sizer.h>
#include <wx/string.h>

#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/AMSDryControl.hpp"
#include "slic3r/GUI/Widgets/AMSFocusMap.hpp"
#include <wx/stattext.h>


namespace Slic3r { namespace GUI {

//Previous definitions
class uiAmsPercentHumidityDryPopup;

class AMSControl : public wxSimplebook
{
public:
    AMSControl(wxWindow *parent, wxWindowID id = wxID_ANY, const wxPoint &pos = wxDefaultPosition, const wxSize &size = wxDefaultSize);
    ~AMSControl();

    void on_retry();

protected:
    std::vector<AMSinfo>       m_ams_info;
    std::vector<AMSinfo>       m_ext_info;
    std::map<std::string, AmsItem*>  m_ams_item_list;

    std::string                      m_dev_id;
    int         m_total_ext_count = 1;
    // Orca: selected lane's device tool; used as the explicit OPCP load target. -1 until selected.
    int         m_selected_tool = -1;
    bool        m_is_opcp = false;
    SwitcherImage *m_switcher{nullptr};       // Orca: filament-switch routing glyph (hidden unless a switch is installed)

    // Orca: "AMS not initialized" warning banner, materialized lazily only when a switch needs it (see show_switcher_status)
    wxBoxSizer*     m_sizer_body{nullptr};
    wxPanel*        tipPanel{nullptr};
    wxBoxSizer*     tipSizer{nullptr};
    wxStaticBitmap* icon{nullptr};
    wxStaticText*   tipText{nullptr};

    /*items*/
    wxBoxSizer* m_sizer_ams_items{nullptr};

    /*ams */

    /*option*/
    wxBoxSizer *m_sizer_ams_option{nullptr};
    wxBoxSizer* m_sizer_option_left{nullptr};
    wxBoxSizer* m_sizer_option_mid{nullptr};
    wxBoxSizer* m_sizer_option_right{nullptr};


    AmsIntroducePopup m_ams_introduce_popup;

    wxWindow *    m_amswin{nullptr};

    Button *m_button_extruder_feed {nullptr};
    Button *m_button_extruder_back {nullptr};
    Button *m_button_auto_refill{ nullptr };
    Button *m_button_topology {nullptr};
    wxStaticBitmap* m_button_ams_setting   {nullptr};
    ScalableBitmap m_button_ams_setting_normal;
    ScalableBitmap m_button_ams_setting_hover;
    ScalableBitmap m_button_ams_setting_press;

    AmsHumidityTipPopup m_Humidity_tip_popup;
    uiAmsPercentHumidityDryPopup* m_percent_humidity_dry_popup;
    AMSDryCtrWin* m_ams_dry_ctr_win;


    // Unified compact flow map: every AMS unit (or every external holder when there is no unit),
    // wires from each lane group and a tool rail with each tool's external spool holder.
    wxPanel*             m_focus_body{nullptr};
    wxWindow*            m_focus_map{nullptr};
    wxWindow*            m_focus_map_content{nullptr};
    wxScrollBar*         m_focus_map_scroll{nullptr};
    int                  m_focus_map_scroll_x{0};
    int                  m_focus_content_width{0};
    int                  m_focus_view_width{0};
    AMSFocusWires*       m_focus_wires{nullptr};
    AMSFocusToolRail*    m_focus_tools{nullptr};
    std::string          m_focus_unit_ams;
    std::vector<FocusToolCell> m_focus_tool_cells;
    int                  m_focus_rail_target{-2};
    MachineObject*       m_focus_machine{nullptr};
    struct ToolRoadState
    {
        std::string      ams_id;
        std::string      can_id;
        AMSPassRoadType  type{AMSPassRoadType::AMS_ROAD_TYPE_NONE};
        AMSPassRoadSTEP  step{AMSPassRoadSTEP::AMS_ROAD_STEP_NONE};
    };
    std::map<int, ToolRoadState> m_tool_roads;

    void CreateFocusView(MachineObject* obj = nullptr);
    void ClearFocusView();
    void RefreshFocusView(MachineObject* obj);
    void LayoutFocusMap();
    void SetFocusMapScroll(int x);
    void OnFocusMapWheel(wxMouseEvent& event);
    void RefreshFocusRail();
    void RefreshFocusWires();
    void FocusAms(const std::string& ams_id);
    bool focus_is_external() const;
    bool is_focus_external_info(const std::string& ams_id) const;
    void OnFocusToolSelected(int tool);
    void UpdateFocusTargetFromLane(const std::string& ams_id, const std::string& slot_id);
    const AMSinfo* FindFocusInfo(const std::string& ams_id) const;
    MachineObject* focus_machine() const;
    std::string FocusExtAmsForTool(int tool) const;
    std::string FocusLoadedLaneForTool(const AMSinfo& info, int tool, MachineObject* machine = nullptr) const;
    std::pair<const AMSinfo*, std::string> FocusLoadedSourceForTool(int tool, MachineObject* machine) const;
    std::vector<int> FocusLaneReach(const std::string& ams_id, const std::string& slot_id) const;
    std::vector<int> FocusUnitReach(const AMSinfo& info) const;
    std::string      FocusUnitForTool(int tool) const;
    bool             FocusToolCoveredByUnit(int tool) const;
    wxString FocusUnitLabel(const AMSinfo& info) const;
    wxString FocusUnitHeader(const AMSinfo& info) const;

public:
    std::string GetCurentAms();
    std::string GetCurrentCan(std::string amsid);
	wxColour GetCanColour(std::string amsid, std::string canid);

    AMSModel m_ams_model{AMSModel::EXT_AMS};
    AMSModel m_ext_model{AMSModel::EXT_AMS};

    void SetAmsModel(AMSModel mode, AMSModel ext_mode) {m_ams_model = mode; m_ext_model = ext_mode;};
    void AmsSelectedSwitch(wxCommandEvent& event);

    void EnableLoadFilamentBtn(bool enable, const std::string& ams_id, const std::string& can_id, const wxString& tips);
    void EnableUnLoadFilamentBtn(bool enable, const std::string& ams_id, const std::string& can_id,const wxString& tips);


    void PlayRridLoading(wxString amsid, wxString canid);
    void StopRridLoading(wxString amsid, wxString canid);

    // Orca: Filament Track Switch awareness. isFilaSwitchReady() resolves the selected machine and
    // returns {installed, ready}; show_switcher_status() toggles the "AMS not initialized" banner.
    std::tuple<bool, bool> isFilaSwitchReady();
    void show_switcher_status(bool show);

    void ClearAms();
    void UpdateAmsDryControl(MachineObject* obj);
    void ShowAmsDryControl(const std::string& ams_id); // opened from the H3C Filament view's dryer box
    void UpdateAms(const std::string   &series_name,
                   const std::string   &printer_type,
                   std::vector<AMSinfo> ams_info,
                   std::vector<AMSinfo> ext_info,
                   DevExtderSystem           data,
                   std::string          dev_id,
                   MachineObject*       obj      = nullptr,
                   bool                 is_reset = true,
                   bool                 test     = false);
    // Orca: simulation-data generator for local AMS-layout testing (no device required)
    std::vector<AMSinfo> GenerateSimulateData();


    void SetAmsStep(std::string ams_id, std::string canid, AMSPassRoadType type, AMSPassRoadSTEP step, int tool = -1);
    void SwitchAms(std::string ams_id);
    int  GetSelectedTool() const { return m_selected_tool; }
    // Select a slot or target tool from the topology dialog.
    void SelectSlot(const std::string& ams_id, const std::string& slot_id, int tool);

    void msw_rescale();
    void on_filament_load(wxCommandEvent &event);
    void on_filament_unload(wxCommandEvent &event);
    void auto_refill(wxCommandEvent& event);
    void on_ams_setting_click(wxMouseEvent &event);
    void on_extrusion_cali(wxCommandEvent &event);
    void on_topology_click(wxCommandEvent &event);
    void on_ams_setting_click(wxCommandEvent &event);
    void on_clibration_again_click(wxMouseEvent &event);
    void on_clibration_cancel_click(wxMouseEvent &event);
    void Reset();

    void show_auto_refill(bool show);
    void enable_ams_setting(bool en);
    void show_vams_kn_value(bool show);
    void post_event(wxEvent&& event);

    virtual bool Enable(bool enable = true);
    void parse_object(MachineObject* obj);

private:
    std::string get_filament_id(const std::string& ams_id, const std::string& can_id);

    // Each unit and holder is shown once.
    AmsItem* find_item(const std::string& ams_id) const;
    void     select_first_can(AmsItem* item);

public:
};

}} // namespace Slic3r::GUI

#endif // !slic3r_GUI_amscontrol_hpp_
