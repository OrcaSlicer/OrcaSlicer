//**********************************************************/
/* File: wgtDeviceNozzleRack.h
*  Description: The panel with rack and nozzles
*
*  \n class wgtDeviceNozzleRackArea;
*  \n class wgtDeviceNozzleRackNozzleItem;
*  \n class wgtDeviceNozzleRackToolHead;
*  \n class wgtDeviceNozzleRackPos;
************************************************************/

#pragma once
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"

#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include "slic3r/GUI/Widgets/AnimaController.hpp"

#include <utility>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <wx/panel.h>
#include <wx/simplebook.h>
#include <memory>
#include <wx/string.h>
#include <wx/sizer.h>
#include <functional> // H3C_P5

// Previous definitions
class Button;
class Label;
class ScalableBitmap;
class ScalableButton;
namespace Slic3r
{
    struct DevNozzle;
    class DevNozzleRack;
    class MachineObject; // H3C_FILA
namespace GUI
{
    class wgtDeviceNozzleRackArea;
    class wgtDeviceNozzleRackNozzleItem;
    class wgtDeviceNozzleRackToolHead;
    class wgtDeviceNozzleRackPos;
    class wgtDeviceNozzleRackTitle;
    class wgtDeviceNozzleRackUpgradeDlg;
    class wgtDeviceNozzleRackDirect; // H3C_NATIVE
    class wgtDeviceH3CFilament; // H3C_FILA
}
};

// Events
wxDECLARE_EVENT(EVT_NOZZLE_RACK_NOZZLE_ITEM_SELECTED, wxCommandEvent);

namespace Slic3r::GUI
{
class wgtDeviceNozzleRack : public wxPanel
{
public:
    wgtDeviceNozzleRack(wxWindow* parent,
                        wxWindowID id = wxID_ANY,
                        const wxPoint& pos = wxDefaultPosition,
                        const wxSize& size = wxDefaultSize,
                        long style = wxTAB_TRAVERSAL);
    ~wgtDeviceNozzleRack() = default;

public:
    void UpdateRackInfo(std::shared_ptr<DevNozzleRack> rack);
    void Rescale();

private:
    void CreateGui();

private:
    std::weak_ptr<DevNozzleRack> m_nozzle_rack;

    // GUI
    wgtDeviceNozzleRackToolHead* m_toolhead_panel{ nullptr };
    wgtDeviceNozzleRackArea* m_rack_area{ nullptr };
    wxPanel* m_separator{ nullptr };                    // H3C_NATIVE
    wgtDeviceNozzleRackDirect* m_direct_panel{ nullptr }; // H3C_NATIVE
};


class wgtDeviceNozzleRackToolHead : public wxPanel
{
public:
    wgtDeviceNozzleRackToolHead(wxWindow* parent) : wxPanel(parent) { CreateGui();}

public:
    void UpdateToolHeadInfo(const DevNozzle& extruder_nozzle);
    void Rescale();

private:
    void CreateGui();

private:
    bool m_extruder_nozzle_exist = false;
    std::string m_filament_color;

    // GUI
    ScalableBitmap* m_extruder_nozzle_normal = nullptr;
    ScalableBitmap* m_extruder_nozzle_empty = nullptr;
    wxStaticBitmap* m_toolhead_icon;

    Label*  m_nozzle_diamenter_label;
    Label*  m_nozzle_flowtype_label;
};


class wgtDeviceNozzleRackArea : public wxPanel
{
public:
    wgtDeviceNozzleRackArea(wxWindow* parent) : wxPanel(parent) { CreateGui();}

public:
    void UpdateRackInfo(std::weak_ptr<DevNozzleRack> rack);
    void Rescale();

private:
    void CreateGui();
    StaticBox* CreateNozzleBox(const std::vector<int> nozzle_idxes);
    wxSizer* CreateRefreshBook(wxPanel* parent);

    // updates
    void UpdateNozzleItems(const std::unordered_map<int, wgtDeviceNozzleRackNozzleItem*>& nozzle_items,
        std::shared_ptr<DevNozzleRack> nozzle_rack);

    // events
    void OnBtnHotendsInfos(wxCommandEvent& evt);
    void OnBtnReadAll(wxCommandEvent& evt);

private:
    std::weak_ptr<DevNozzleRack> m_nozzle_rack;
    DevNozzleRack::RackPos m_rack_pos = DevNozzleRack::RACK_POS_UNKNOWN;
    DevNozzleRack::RackStatus m_rack_status = DevNozzleRack::RACK_STATUS_UNKNOWN;

    // GUI
    wxSimplebook* m_simple_book{ nullptr };
    wxPanel* m_panel_content{ nullptr };
    wxPanel* m_panel_refresh{ nullptr };

    wgtDeviceNozzleRackTitle* m_title_nozzle_rack;
    wxBoxSizer* m_hotends_sizer;
    StaticBox* m_arow_nozzles_box;
    StaticBox* m_brow_nozzles_box;
    std::unordered_map<int, wgtDeviceNozzleRackNozzleItem*> m_nozzle_items;

    wgtDeviceNozzleRackPos* m_rack_pos_panel;

    Button* m_btn_hotends_infos;
    Button* m_btn_read_all;

    /* refresh book */
    Label* m_progress_refresh{ nullptr };
    AnimaIcon* m_refresh_icon{ nullptr };

    wgtDeviceNozzleRackUpgradeDlg* m_rack_upgrade_dlg = nullptr;
};

class wgtDeviceNozzleRackPos : public wxPanel
{
public:
    explicit wgtDeviceNozzleRackPos(wxWindow* parent) : wxPanel(parent) { CreateGui();}

public:
    void UpdateRackPos(const std::shared_ptr<DevNozzleRack>& rack);
    void Rescale();

private:
    void CreateGui();

    void UpdateRackPos(DevNozzleRack::RackPos new_pos,
                       DevNozzleRack::RackStatus new_status,
                       bool is_reading);

    // events
    void OnMoveRackUp(wxCommandEvent& evt);
    void OnMoveRackDown(wxCommandEvent& evt);
    void OnBtnHomingRack(wxCommandEvent& evt);

private:
    std::weak_ptr<DevNozzleRack> m_rack;
    DevNozzleRack::RackPos m_rack_pos = DevNozzleRack::RACK_POS_UNKNOWN;
    DevNozzleRack::RackStatus m_rack_status = DevNozzleRack::RACK_STATUS_UNKNOWN;

    // GUI
    StaticBox* m_rowup_panel;
    ScalableButton* m_btn_rowup;
    Label* m_label_rowup_status{ nullptr };
    Label* m_label_rowup{ nullptr };

    StaticBox* m_rowbottom_panel;
    ScalableButton* m_btn_rowbottom_up;
    Label* m_label_rowbottom_status{ nullptr };
    Label* m_label_rowbottom{ nullptr };

    ScalableButton* m_btn_homing{ nullptr };
};

class wgtDeviceNozzleRackNozzleItem : public StaticBox
{
public:
    enum NOZZLE_STATUS
    {
        NOZZLE_EMPTY,
        NOZZLE_NORMAL,
        NOZZLE_UNKNOWN,
        NOZZLE_ERROR
    };

public:
    wgtDeviceNozzleRackNozzleItem(wxWindow* parent, int nozzle_id);

public:
    void UpdateInfo(const std::shared_ptr<DevNozzleRack> rack, bool on_rack = true); // on_rack is false means extruder nozzle

    int  GetNozzleId() const { return m_nozzle_id; }
    void SetDisplayIdText(const wxString& text) { m_nozzle_label_id->SetLabel(text);};

    void EnableSelect();;
    void SetSelected(bool selected);
    bool IsSelected() const { return m_is_selected; }

    bool IsDisabled() const { return m_is_disabled; }
    void SetDisable(bool disabled);

    void Rescale();

private:
    void CreateGui();

    void SetNozzleStatus(NOZZLE_STATUS status, const wxString& str1, const wxString& str2, const std::string& color);

    void OnBtnNozzleStatus(wxMouseEvent& evt);
    void OnItemSelected(wxMouseEvent& evt);

private:
    std::weak_ptr<DevNozzleRack> m_rack;

    int           m_nozzle_id; // internal id, from 0 to 5
    std::string   m_filament_color;
    NOZZLE_STATUS m_status      = NOZZLE_STATUS::NOZZLE_EMPTY;

    // select
    bool  m_is_selected = false;
    bool  m_enable_select = false;
    ScalableBitmap* m_nozzle_selected_image{ nullptr };
    wxStaticBitmap* m_nozzle_selected_bitmap{ nullptr };

    // enable or disable
    bool m_is_disabled = false;

    // Images
    ScalableBitmap* m_nozzle_normal_image{ nullptr };
    ScalableBitmap* m_nozzle_empty_image{ nullptr };
    ScalableBitmap* m_nozzle_unknown_image{ nullptr };
    ScalableBitmap* m_nozzle_error_image{ nullptr };

    // GUI
    wxStaticBitmap* m_nozzle_icon{ nullptr };
    Label* m_nozzle_label_id { nullptr };
    Label* m_nozzle_label_1{ nullptr };
    wxStaticBitmap* m_nozzle_status_icon = nullptr;
    Label* m_nozzle_label_2{ nullptr };
};

// H3C_NATIVE: Hotends view for a direct-connected rack (H3C, 9 positions). Ported from
// Bambu Studio's Device page (PageHotend / ResolverSlotState) and drawn with wx primitives.
class wgtDeviceNozzleRackDirect : public wxPanel
{
public:
    explicit wgtDeviceNozzleRackDirect(wxWindow* parent);

public:
    void UpdateRackInfo(std::shared_ptr<DevNozzleRack> rack);
    void Rescale();

private:
    struct CardInfo
    {
        bool        valid   = false; // the printer reported a nozzle at this address
        bool        mounted = false; // on the toolhead (Studio shows "Taken")
        bool        tool    = false; // tool connected in the holder
        int         cur     = -1;
        int         tgt     = -1;
        int         trend   = 0;     // 0 steady, 1 heating, 2 cooling
        wxString    diameter;
        wxString    flow;
        std::string color;           // filament colour hex, empty when none
        bool        has_filament = false;

        bool operator==(const CardInfo& o) const
        {
            return valid == o.valid && mounted == o.mounted && tool == o.tool && cur == o.cur && tgt == o.tgt &&
                   trend == o.trend && diameter == o.diameter && flow == o.flow && color == o.color &&
                   has_filament == o.has_filament;
        }
        bool operator!=(const CardInfo& o) const { return !(*this == o); }
    };

    void OnPaint(wxPaintEvent& evt);
    void OnLeftUp(wxMouseEvent& evt);
    void OnBtnReadAll(wxCommandEvent& evt);
    void Render(wxDC& dc);
    void DrawCard(wxDC& dc, const wxRect& rc, int pos, const CardInfo& c);
    void OnBtnRackMove(int action);               // H3C_P5C: 1 lift, 2 lower, 0 centre (Studio's action ids)
    void UpdateRackButtons(const std::shared_ptr<DevNozzleRack>& rack); // H3C_P5C

private:
    std::weak_ptr<DevNozzleRack> m_rack;
    std::vector<CardInfo>        m_cards;
    std::vector<wxRect>          m_menu_rects; // the "..." area of each card, opens Hotends Info
    Button*                      m_btn_read_all{ nullptr };
    Button*                      m_btn_rack_lift{ nullptr };   // H3C_P5C
    Button*                      m_btn_rack_center{ nullptr };
    Button*                      m_btn_rack_lower{ nullptr };
};

// H3C_FILA: Filament view for a direct-connected rack (H3C). Ported from Bambu Studio's Device
// page Filament tab: positions in two tiers, Ext tags on virtual trays, dryer box and humidity
// chips, feed lines into the hotends. Drawn with wx primitives; read-only (controls come later).
class wgtDeviceH3CFilament : public wxPanel
{
public:
    explicit wgtDeviceH3CFilament(wxWindow* parent);

public:
    void UpdateByObj(MachineObject* obj);
    void Rescale();
    // H3C_P5: the clicked position is the target of Load / Unload
    bool GetSelection(std::string& ams_id, std::string& slot_id) const;
    void SetSelectionChanged(std::function<void()> fn) { m_on_selection = std::move(fn); }
    // H3C_P5B: a click on a dryer box (outside the cards) asks to open the dryer dialog for that AMS
    void SetDryerClicked(std::function<void(const std::string&)> fn) { m_on_dryer = std::move(fn); }

private:
    struct PosInfo
    {
        bool     nozzle  = false; // the printer reports a hotend at this address
        bool     mounted = false; // that hotend is on the toolhead
        bool     bound   = false; // a filament slot is bound to this hotend
        bool     ext     = false; // the bound slot is a virtual tray (Studio "Ext")
        bool     tray    = false; // filament present in the bound slot
        bool     feed    = false; // filament at the hotend inlet
        int      dryer   = -1;    // key of the dryer zone holding the bound slot, -1 none
        wxColour colour;
        wxString name;
        wxString diameter;
        wxString flow;
        std::string ams_id;  // H3C_P5: bound slot, as the AMS load/unload flow names it
        std::string slot_id;
    };
    struct DryerInfo
    {
        int  key      = -1;
        int  humidity = -1;
        bool drying   = false;
    };

    void OnPaint(wxPaintEvent& evt);
    void Render(wxDC& dc);
    void DrawHumidityChip(wxDC& dc, int x, int y, int humidity, const wxString& second_line, const wxColour& second_clr, bool one_line = false); // H3C_P5D one_line
    void OnLeftDown(wxMouseEvent& evt);           // H3C_P5
    int  HitTestCard(const wxPoint& pt) const;     // H3C_P5: position index under pt, -1 none

private:
    std::vector<PosInfo>   m_pos;
    std::vector<DryerInfo> m_dryers;
    int                    m_env_humidity = -1;
    int                    m_env_temp     = -1000; // -1000 means unknown
    std::string            m_signature;            // repaint only when what we draw changes
    int                    m_selected = -1;        // H3C_P5: picked position, -1 none
    std::function<void()>  m_on_selection;         // H3C_P5
    std::function<void(const std::string&)> m_on_dryer;            // H3C_P5B
    std::vector<std::pair<wxRect, std::string>> m_dryer_rects;     // H3C_P5B: box (with its chip) -> AMS id
};

};// end of namespace Slic3r::GUI