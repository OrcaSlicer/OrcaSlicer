#include "AMSControl.hpp"
#include "Label.hpp"
#include "../I18N.hpp"
#include "../GUI_App.hpp"

#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/DeviceTab/uiAmsHumidityPopup.h"

#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"

#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/AmsMappingPopup.hpp"
#include "slic3r/GUI/AMSDryControl.hpp"
#include <wx/scrolwin.h>
#include <wx/panel.h>
#include "slic3r/GUI/Widgets/AMSItem.hpp"
#include "slic3r/GUI/Widgets/AMSTopologyDialog.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <cstddef>
#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <string>
#include <wx/colour.h>
#include <vector>
#include <utility>
#include <cassert>
#include <memory>
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/Event.hpp"
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <wx/font.h>
#include <wx/simplebook.h>
#include <wx/dcgraph.h>
#include <wx/artprov.h>

#include <boost/log/trivial.hpp>
#include <wx/string.h>
#include "slic3r/GUI/DeviceCore/DevUtil.h"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/wxExtensions.hpp"


namespace Slic3r { namespace GUI {

namespace {

bool has_tool(const std::vector<int>& tools, int tool)
{
    return std::find(tools.begin(), tools.end(), tool) != tools.end();
}

bool external_loaded(DevExtderSystem* ext_sys, const std::string& ams_id, int tool)
{
    if (!ext_sys || tool < 0)
        return false;
    const auto ext = ext_sys->GetExtderById(tool);
    if (!ext || !ext->HasFilamentInExt())
        return false;
    const DevAmsSlotInfo& now = ext->GetSlotNow();
    return now.ams_id == ams_id && now.slot_id == "0";
}

wxColour internal_loaded_colour(DevExtderSystem* ext_sys, const AMSinfo& info, int tool, bool dark)
{
    if (!ext_sys || tool < 0)
        return {};
    const auto ext = ext_sys->GetExtderById(tool);
    if (!ext || !ext->HasFilamentInExt())
        return {};
    const DevAmsSlotInfo& now = ext->GetSlotNow();
    if (now.ams_id != info.ams_id)
        return {};
    bool found = false;
    const Caninfo can = info.get_caninfo(now.slot_id, found);
    if (!found || can.is_empty || can.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY ||
        can.material_state == AMSCanType::AMS_CAN_TYPE_NONE)
        return {};
    const wxColour colour = can.material_colour;
    return !dark && colour.GetLuminance() > 0.9 ? AMS_CONTROL_GRAY500 : colour;
}

} // namespace


AMSControl::AMSControl(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size)
    : wxSimplebook(parent, wxID_ANY, pos, size)
    , m_Humidity_tip_popup(AmsHumidityTipPopup(this))
    , m_percent_humidity_dry_popup(new uiAmsPercentHumidityDryPopup(this))
    , m_ams_introduce_popup(AmsIntroducePopup(this))
    , m_ams_dry_ctr_win(new AMSDryCtrWin(this))
{
    Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (dev) {
        MachineObject *obj = dev->get_selected_machine();
        parse_object(obj);
    }

    SetBackgroundColour(*wxWHITE);
    // normal mode
    //Freeze();
    m_sizer_body = new wxBoxSizer(wxVERTICAL);
    m_amswin                 = new wxWindow(this, wxID_ANY);
    m_amswin->SetBackgroundColour(*wxWHITE);
    m_amswin->SetSize(wxSize(FromDIP(578), -1));
    m_amswin->SetMinSize(wxSize(FromDIP(578), -1));


    m_sizer_ams_items = new wxBoxSizer(wxHORIZONTAL);

    m_sizer_ams_option = new wxBoxSizer(wxHORIZONTAL);
    m_sizer_option_left = new wxBoxSizer(wxHORIZONTAL);
    m_sizer_option_mid = new wxBoxSizer(wxHORIZONTAL);
    m_sizer_option_right = new wxBoxSizer(wxHORIZONTAL);

    auto m_panel_option_left    = new wxPanel(m_amswin);
    auto m_panel_option_right   = new wxPanel(m_amswin);

    m_panel_option_left->SetBackgroundColour(*wxWHITE);
    m_panel_option_right->SetBackgroundColour(*wxWHITE);

    m_panel_option_left->SetSizer(m_sizer_option_left);
    m_panel_option_right->SetSizer(m_sizer_option_right);

    m_panel_option_left->SetMinSize(wxSize(FromDIP(250), -1));
    m_panel_option_left->SetMaxSize(wxSize(FromDIP(250), -1));

    m_panel_option_right->SetMinSize(wxSize(FromDIP(180), -1));
    m_panel_option_right->SetMaxSize(wxSize(FromDIP(180), -1));

    /*option left*/
    m_button_auto_refill = new Button(m_panel_option_left, _L("Auto Refill"));
    m_button_auto_refill->SetStyle(ButtonStyle::Regular, ButtonType::Choice);

    m_button_ams_setting_normal = ScalableBitmap(this, "ams_setting_normal", 24);
    m_button_ams_setting_hover = ScalableBitmap(this, "ams_setting_hover", 24);
    m_button_ams_setting_press = ScalableBitmap(this, "ams_setting_press", 24);

    m_button_ams_setting = new wxStaticBitmap(m_panel_option_left, wxID_ANY, m_button_ams_setting_normal.bmp(), wxDefaultPosition, wxSize(FromDIP(24), FromDIP(24)));
    m_button_ams_setting->SetMinSize(wxSize(FromDIP(24), FromDIP(24)));
    m_button_ams_setting->SetMaxSize(wxSize(FromDIP(24), FromDIP(24)));
    m_button_topology = new Button(m_panel_option_left, _L("Topology"));
    m_button_topology->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    // TRN A button that opens the filament topology overview dialog.
    m_button_topology->SetToolTip(_L("Show the filament topology"));
    m_button_topology->Connect(wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler(AMSControl::on_topology_click), NULL, this);

    m_sizer_option_left->Add(m_button_auto_refill, 0, wxALIGN_CENTER, 0);
    m_sizer_option_left->Add(0, 0, 0, wxLEFT, FromDIP(10));
    m_sizer_option_left->Add(m_button_ams_setting, 0, wxALIGN_CENTER, 0);
    m_sizer_option_left->Add(0, 0, 0, wxLEFT, FromDIP(10));
    m_sizer_option_left->Add(m_button_topology, 0, wxALIGN_CENTER, 0);


    /*option mid*/
    // Orca: filament-switch routing glyph; hidden by default so it stays inert (zero layout impact)
    // on any printer without a Filament Track Switch. Shown from UpdateAms only when installed.
    m_switcher = new SwitcherImage(m_amswin, wxID_ANY, "fila_switch", wxSize(FromDIP(29), FromDIP(16)), wxDefaultPosition);
    m_switcher->Hide();
    m_sizer_option_mid->Add(m_switcher, 0, wxALIGN_CENTER | wxLEFT, FromDIP(6));


    /*option right*/
    m_button_extruder_feed = new Button(m_panel_option_right, _L("Load"));
    m_button_extruder_feed->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_button_extruder_feed->EnableTooltipEvenDisabled();


    if (wxGetApp().app_config->get("language") == "de_DE") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "fr_FR") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "ru_RU") m_button_extruder_feed->SetLabel("Load");
    if (wxGetApp().app_config->get("language") == "nl_NL") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "hu_HU") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "ja_JP") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "sv_SE") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "cs_CZ") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "uk_UA") m_button_extruder_feed->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "pt_BR") m_button_extruder_feed->SetLabel("Load");

    m_button_extruder_back = new Button(m_panel_option_right, _L("Unload"));
    m_button_extruder_back->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_button_extruder_back->EnableTooltipEvenDisabled();

    if (wxGetApp().app_config->get("language") == "de_DE") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "fr_FR") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "ru_RU") m_button_extruder_back->SetLabel("Unload");
    if (wxGetApp().app_config->get("language") == "nl_NL") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "hu_HU") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "ja_JP") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "sv_SE") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "cs_CZ") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "uk_UA") m_button_extruder_back->SetFont(Label::Body_9);
    if (wxGetApp().app_config->get("language") == "pt_BR") m_button_extruder_back->SetLabel("Unload");


    //m_sizer_option_right->Add(0, 0, 1, wxEXPAND, 0);
    m_sizer_option_right->Add(m_button_extruder_back, 0, wxLEFT, FromDIP(0));
    m_sizer_option_right->Add(m_button_extruder_feed, 0, wxLEFT, FromDIP(10));

    m_panel_option_left->Layout();
    m_panel_option_right->Layout();

    m_sizer_ams_option->Add(m_panel_option_left, 0, wxALIGN_TOP, 0);
    m_sizer_ams_option->Add( 0, 0, 1, wxEXPAND, 0);
    m_sizer_ams_option->Add(m_sizer_option_mid, 0, wxALIGN_TOP, 0);
    m_sizer_ams_option->Add( 0, 0, 1, wxEXPAND, 0);
    m_sizer_ams_option->Add(m_panel_option_right, 0, wxALIGN_TOP, 0);


    m_sizer_body->Add(m_sizer_ams_items, 0, wxALIGN_CENTER, 0);
    m_sizer_body->Add(m_sizer_ams_option, 0, wxEXPAND | wxTOP, FromDIP(10));

    m_amswin->SetSizer(m_sizer_body);
    m_amswin->Layout();
    m_amswin->Fit();
    //Thaw();

    SetSize(m_amswin->GetSize());
    SetMinSize(m_amswin->GetSize());


    AddPage(m_amswin, wxEmptyString, false);


    m_button_extruder_feed->Connect(wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler(AMSControl::on_filament_load), NULL, this);
    m_button_extruder_back->Connect(wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler(AMSControl::on_filament_unload), NULL, this);
    m_button_auto_refill->Connect(wxEVT_COMMAND_BUTTON_CLICKED, wxCommandEventHandler(AMSControl::auto_refill), NULL, this);

    m_button_ams_setting->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) {
        m_button_ams_setting->SetBitmap(m_button_ams_setting_hover.bmp());
        e.Skip();
    });
    m_button_ams_setting->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
        m_button_ams_setting->SetBitmap(m_button_ams_setting_press.bmp());
        on_ams_setting_click(e);
        e.Skip();
    });

    m_button_ams_setting->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) {
        m_button_ams_setting->SetBitmap(m_button_ams_setting_normal.bmp());
        e.Skip();
    });

    Bind(EVT_AMS_SHOW_HUMIDITY_TIPS, [this](wxCommandEvent& evt) {
        uiAmsHumidityInfo *info    = (uiAmsHumidityInfo *) evt.GetClientData();
        if (info)
        {
            Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
            MachineObject *obj = nullptr;
            if (dev) {
                obj = dev->get_selected_machine();
            }

            // An OPCP unit opens the drying window when its manifest gives it a dryer, whatever it looks like.
            const DevAms* dev_ams    = obj && obj->is_opcp() ? obj->GetFilaSystem()->GetAmsById(info->ams_id) : nullptr;
            const bool    opcp_dryer = dev_ams && dev_ams->IsSupportRemoteDry(obj);

            if (info->ams_type == AMSModel::GENERIC_AMS && !opcp_dryer)
            {
                wxPoint img_pos = ClientToScreen(wxPoint(0, 0));
                wxPoint popup_pos(img_pos.x - m_Humidity_tip_popup.GetSize().GetWidth() + FromDIP(150), img_pos.y - FromDIP(80));
                m_Humidity_tip_popup.Position(popup_pos, wxSize(0, 0));

                int humidity_value = info->humidity_display_idx;
                if (humidity_value > 0 && humidity_value <= 5) { m_Humidity_tip_popup.set_humidity_level(humidity_value); }
                m_Humidity_tip_popup.Popup();
            } else if (opcp_dryer || (obj && obj->is_support_remote_dry && (info->ams_type == AMSModel::N3F_AMS || info->ams_type == AMSModel::N3S_AMS))){
                m_ams_dry_ctr_win->set_ams_id(info->ams_id);

                wxPoint img_pos = ClientToScreen(wxPoint(0, 0));
                wxPoint popup_pos(img_pos.x - m_ams_dry_ctr_win->GetSize().GetWidth() + FromDIP(150), img_pos.y - FromDIP(80));
                m_ams_dry_ctr_win->Move(popup_pos);
                m_ams_dry_ctr_win->ShowModal();
            } else {
                m_percent_humidity_dry_popup->UpdateInfo(info);

                wxPoint img_pos = ClientToScreen(wxPoint(0, 0));
                wxPoint popup_pos(img_pos.x - m_percent_humidity_dry_popup->GetSize().GetWidth() + FromDIP(150), img_pos.y - FromDIP(80));
                m_percent_humidity_dry_popup->Move(popup_pos);
                m_percent_humidity_dry_popup->ShowModal();
            }
        }

        delete info;
    });
    Bind(EVT_AMS_ON_SELECTED, &AMSControl::AmsSelectedSwitch, this);
}

void AMSControl::on_retry()
{
    post_event(wxCommandEvent(EVT_AMS_RETRY));
}

AMSControl::~AMSControl()
{
    if (m_ams_dry_ctr_win) {
        delete m_ams_dry_ctr_win;
    }
}

std::string AMSControl::GetCurentAms()
{
    return m_focus_unit_ams;
}

std::string AMSControl::GetCurrentCan(std::string amsid)
{
    AmsItem* item = find_item(amsid);
    return item ? item->GetCurrentCan() : std::string();
}

void AMSControl::AmsSelectedSwitch(wxCommandEvent& event) {
    const std::string ams_id_selected = std::to_string(event.GetInt());
    const std::string slot_id = event.GetString().ToStdString();
    m_focus_unit_ams = ams_id_selected;
    UpdateFocusTargetFromLane(ams_id_selected, slot_id);
    for (auto& entry : m_ams_item_list) {
        AmsItem* item = entry.second;
        if (!item || item->get_ams_id() == ams_id_selected)
            continue;
        item->ClearSelection();
    }
    RefreshFocusRail();
}

wxColour AMSControl::GetCanColour(std::string amsid, std::string canid)
{
    wxColour col = *wxWHITE;
    for (auto i = 0; i < m_ams_info.size(); i++) {
        if (m_ams_info[i].ams_id == amsid) {
            for (auto o = 0; o < m_ams_info[i].cans.size(); o++) {
                if (m_ams_info[i].cans[o].can_id == canid) {
                    col = m_ams_info[i].cans[o].material_colour;
                }
            }
        }
    }
    return col;
}

void AMSControl::EnableLoadFilamentBtn(bool enable, const std::string& ams_id, const std::string& can_id,const wxString& tips)
{
    m_button_extruder_feed->Enable(enable);
    if (m_button_extruder_feed->GetToolTipText() != tips) {
        BOOST_LOG_TRIVIAL(info) << "ams_id=" << ams_id << ", can_id=" << can_id << "  Set Load Filament Button ToolTip : " << tips.ToUTF8();
        m_button_extruder_feed->SetToolTip(tips);
    }
}

void AMSControl::EnableUnLoadFilamentBtn(bool enable, const std::string& ams_id, const std::string& can_id,const wxString& tips)
{
    m_button_extruder_back->Enable(enable);
    if (m_button_extruder_back->GetToolTipText() != tips) {
        BOOST_LOG_TRIVIAL(info) << "ams_id=" << ams_id << ", can_id=" << can_id << "  Set Unload Filament Button ToolTip : " << tips.ToUTF8();
        m_button_extruder_back->SetToolTip(tips);
    }
}

void AMSControl::PlayRridLoading(wxString amsid, wxString canid)
{
    if (AmsItem* item = find_item(amsid.ToStdString()))
        item->PlayRridLoading(canid);
}

void AMSControl::StopRridLoading(wxString amsid, wxString canid)
{
    if (AmsItem* item = find_item(amsid.ToStdString()))
        item->StopRridLoading(canid);
}

void AMSControl::msw_rescale()
{
    m_button_ams_setting_normal.msw_rescale();
    m_button_ams_setting_hover.msw_rescale();
    m_button_ams_setting_press.msw_rescale();
    m_button_ams_setting->SetBitmap(m_button_ams_setting_normal.bmp());

    if (m_button_extruder_feed) m_button_extruder_feed->Rescale(); // ORCA
    if (m_button_extruder_back) m_button_extruder_back->Rescale(); // ORCA
    if (m_button_auto_refill) m_button_auto_refill->Rescale();     // ORCA
    if (m_button_topology) m_button_topology->Rescale();
    if (m_button_ams_setting) m_button_ams_setting->SetMinSize(wxSize(FromDIP(25), FromDIP(24)));


    for (auto ams_item : m_ams_item_list) {
        if (ams_item.second){
            ams_item.second->msw_rescale();
        }
    }

    const wxColour focus_bg = StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
    if (m_focus_body) m_focus_body->SetBackgroundColour(focus_bg);
    if (m_focus_map) m_focus_map->SetBackgroundColour(focus_bg);
    if (m_focus_map_content) m_focus_map_content->SetBackgroundColour(focus_bg);
    if (m_focus_map_scroll && m_focus_map_scroll->GetParent())
        m_focus_map_scroll->GetParent()->SetBackgroundColour(focus_bg);
    if (m_focus_tools)
        m_focus_tools->msw_rescale();
    LayoutFocusMap();

    if (m_percent_humidity_dry_popup){
        m_percent_humidity_dry_popup->msw_rescale();
    }

    if (m_ams_dry_ctr_win) {
        m_ams_dry_ctr_win->msw_rescale();
    }

    m_Humidity_tip_popup.msw_rescale();

    Layout();
    Refresh();
}

void AMSControl::ClearAms() {
    ClearFocusView();
    m_sizer_ams_items->Clear(false);
    m_ams_item_list.clear();
    m_tool_roads.clear();
    m_selected_tool = -1;
    m_focus_machine = nullptr;
}

AmsItem* AMSControl::find_item(const std::string& ams_id) const
{
    const auto it = m_ams_item_list.find(ams_id);
    return it != m_ams_item_list.end() ? it->second : nullptr;
}

void AMSControl::select_first_can(AmsItem* item)
{
    if (!item || item->get_can_lib_list().empty())
        return;
    const std::string can_id = item->get_ams_info().cans.empty() ? "0" : item->get_ams_info().cans.front().can_id;
    item->SelectCan(can_id);
}

const AMSinfo* AMSControl::FindFocusInfo(const std::string& ams_id) const
{
    for (const auto& info : m_ams_info)
        if (info.ams_id == ams_id)
            return &info;
    for (const auto& info : m_ext_info)
        if (info.ams_id == ams_id)
            return &info;
    return nullptr;
}

bool AMSControl::is_focus_external_info(const std::string& ams_id) const
{
    return std::any_of(m_ext_info.begin(), m_ext_info.end(),
                       [&ams_id](const AMSinfo& info) { return info.ams_id == ams_id; });
}

wxString AMSControl::FocusUnitLabel(const AMSinfo& info) const
{
    DeviceManager* dev = wxTheApp ? GUI::wxGetApp().getDeviceManager() : nullptr;
    MachineObject* obj = dev ? dev->get_selected_machine() : nullptr;
    int ams_id = -1;
    try { ams_id = std::stoi(info.ams_id); } catch (...) {}
    const int index = static_cast<int>(std::find_if(m_ams_info.begin(), m_ams_info.end(),
                                                    [&info](const AMSinfo& i) { return i.ams_id == info.ams_id; }) -
                                       m_ams_info.begin());
    return ams_unit_label(obj, ams_id, std::max(0, index));
}

wxString AMSControl::FocusUnitHeader(const AMSinfo& info) const
{
    const wxString name = info.display_name.empty() ? format_wxstr(_L("AMS %1%"), wxString::FromUTF8(info.ams_id))
                                                    : wxString::FromUTF8(info.display_name);
    return FocusUnitLabel(info) + " · " + name;
}

std::vector<int> AMSControl::FocusLaneReach(const std::string& ams_id, const std::string& slot_id) const
{
    const AMSinfo* info = FindFocusInfo(ams_id);
    if (!info)
        return {};
    if (is_focus_external_info(ams_id)) {
        return info->nozzle_id >= 0 ? std::vector<int>{info->nozzle_id} : std::vector<int>{};
    }
    const int pos = info->can_position(slot_id);
    int slot = -1;
    try { slot = std::stoi(slot_id); } catch (...) {}
    if (m_is_opcp) {
        const bool has_can_tools = pos >= 0 && pos < static_cast<int>(info->cans.size()) && !info->cans[static_cast<size_t>(pos)].tool_ids.empty();
        const bool has_lane_tools = slot >= 0 && slot < static_cast<int>(info->lane_tools.size()) && !info->lane_tools[static_cast<size_t>(slot)].empty();
        if (!has_can_tools && !has_lane_tools && info->feeds.empty())
            return {};
    }
    if (pos >= 0 && pos < static_cast<int>(info->cans.size())) {
        const std::vector<int> tools = info->can_tools(info->cans[static_cast<size_t>(pos)]);
        if (!tools.empty())
            return tools;
    }
    if (slot >= 0 && slot < static_cast<int>(info->lane_tools.size()) && !info->lane_tools[static_cast<size_t>(slot)].empty())
        return info->lane_tools[static_cast<size_t>(slot)];
    if (info->nozzle_id >= 0)
        return {info->nozzle_id};
    return {};
}

std::vector<int> AMSControl::FocusUnitReach(const AMSinfo& info) const
{
    if (is_focus_external_info(info.ams_id))
        return info.nozzle_id >= 0 ? std::vector<int>{info.nozzle_id} : std::vector<int>{};
    if (m_is_opcp) {
        bool bound = !info.feeds.empty();
        for (const auto& tools : info.lane_tools)
            if (!tools.empty()) { bound = true; break; }
        if (!bound)
            for (const Caninfo& can : info.cans)
                if (!can.tool_ids.empty()) { bound = true; break; }
        if (!bound)
            return {};
    }
    std::set<int> reach;
    for (const Caninfo& can : info.cans) {
        const std::vector<int> tools = info.can_tools(can);
        reach.insert(tools.begin(), tools.end());
    }
    for (const auto& tools : info.lane_tools)
        reach.insert(tools.begin(), tools.end());
    if (reach.empty())
        reach.insert(info.feeds.begin(), info.feeds.end());
    if (reach.empty() && info.nozzle_id >= 0)
        reach.insert(info.nozzle_id);
    return std::vector<int>(reach.begin(), reach.end());
}

std::string AMSControl::FocusUnitForTool(int tool) const
{
    if (tool < 0)
        return {};
    for (const AMSinfo& info : m_ams_info)
        if (has_tool(FocusUnitReach(info), tool))
            return info.ams_id;
    return {};
}

bool AMSControl::FocusToolCoveredByUnit(int tool) const
{
    return !FocusUnitForTool(tool).empty();
}

std::string AMSControl::FocusExtAmsForTool(int tool) const
{
    if (tool < 0)
        return {};
    for (const auto& info : m_ext_info)
        if (info.nozzle_id == tool)
            return info.ams_id;
    for (const auto& info : m_ext_info) {
        try {
            if (VIRTUAL_TRAY_MAIN_ID - std::stoi(info.ams_id) == tool)
                return info.ams_id;
        } catch (...) {}
    }
    return {};
}

MachineObject* AMSControl::focus_machine() const
{
    if (m_focus_machine)
        return m_focus_machine;
    DeviceManager* dev = wxTheApp ? GUI::wxGetApp().getDeviceManager() : nullptr;
    return dev ? dev->get_selected_machine() : nullptr;
}

std::string AMSControl::FocusLoadedLaneForTool(const AMSinfo& info, int tool, MachineObject* machine) const
{
    if (tool < 0)
        return {};
    MachineObject* obj = machine ? machine : focus_machine();
    DevExtderSystem* ext_sys = obj ? obj->GetExtderSystem() : nullptr;
    if (!ext_sys)
        return {};
    const auto ext = ext_sys->GetExtderById(tool);
    if (!ext || !ext->HasFilamentInExt())
        return {};
    const DevAmsSlotInfo& now = ext->GetSlotNow();
    if (now.ams_id != info.ams_id || now.slot_id.empty())
        return {};
    const int pos = info.can_position(now.slot_id);
    if (is_focus_external_info(info.ams_id))
        return pos >= 0 ? now.slot_id : std::string();
    int slot = -1;
    try { slot = std::stoi(now.slot_id); } catch (...) {}
    const bool known_lane = pos >= 0 || (slot >= 0 && slot < static_cast<int>(info.lane_tools.size()));
    if (!known_lane || !has_tool(FocusLaneReach(info.ams_id, now.slot_id), tool))
        return {};
    return now.slot_id;
}

std::pair<const AMSinfo*, std::string> AMSControl::FocusLoadedSourceForTool(int tool, MachineObject* machine) const
{
    if (tool < 0)
        return { nullptr, {} };
    for (const AMSinfo& info : m_ams_info) {
        std::string lane = FocusLoadedLaneForTool(info, tool, machine);
        if (!lane.empty())
            return { &info, std::move(lane) };
    }
    for (const AMSinfo& info : m_ext_info) {
        std::string lane = FocusLoadedLaneForTool(info, tool, machine);
        if (!lane.empty())
            return { &info, std::move(lane) };
    }
    return { nullptr, {} };
}

void AMSControl::ClearFocusView()
{
    if (m_focus_body) {
        m_focus_body->DestroyChildren();
        m_focus_body->Destroy();
        m_focus_body = nullptr;
    }
    m_focus_map = nullptr;
    m_focus_map_content = nullptr;
    m_focus_map_scroll = nullptr;
    m_focus_map_scroll_x = 0;
    m_focus_content_width = 0;
    m_focus_view_width = 0;
    m_focus_wires = nullptr;
    m_focus_tools = nullptr;
    m_focus_tool_cells.clear();
    m_focus_unit_ams.clear();
    m_focus_rail_target = -2;
}

void AMSControl::CreateFocusView(MachineObject* obj)
{
    m_switcher->Hide();

    m_sizer_ams_items->Clear(false);
    m_sizer_ams_items->SetOrientation(wxVERTICAL);
    if (wxSizerItem* item = m_sizer_body->GetItem(m_sizer_ams_items))
        item->SetFlag(wxALIGN_CENTER);

    m_focus_body = new wxPanel(m_amswin, wxID_ANY);
    m_focus_body->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
    auto* body_sizer = new wxBoxSizer(wxVERTICAL);
    body_sizer->AddSpacer(FromDIP(6));

    // Every source card, its wires and the tool rail share one horizontal scroll so they stay
    // aligned and a wire touches both ends at every scroll position.
    m_focus_map = new wxWindow(m_focus_body, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_focus_map->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
    m_focus_map->SetMinSize(wxSize(FromDIP(548), FromDIP(268)));
    body_sizer->Add(m_focus_map, 0, wxEXPAND | wxTOP, FromDIP(4));

    m_focus_map_content = new wxWindow(m_focus_map, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_focus_map_content->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
    m_focus_map_content->SetSize(FromDIP(548), FromDIP(268));

    m_focus_wires = new AMSFocusWires(m_focus_map_content);
    m_focus_wires->SetSize(0, FromDIP(198), FromDIP(548), FromDIP(24));

    m_focus_tools = new AMSFocusToolRail(m_focus_map_content,
                                        [this](int tool) { OnFocusToolSelected(tool); });
    m_focus_tools->SetSize(0, FromDIP(222), FromDIP(548), FromDIP(46));

    auto wheel_to_map = [this](wxMouseEvent& event) { OnFocusMapWheel(event); };
    m_focus_map->Bind(wxEVT_MOUSEWHEEL, wheel_to_map);
    m_focus_map_content->Bind(wxEVT_MOUSEWHEEL, wheel_to_map);
    m_focus_wires->Bind(wxEVT_MOUSEWHEEL, wheel_to_map);
    m_focus_tools->Bind(wxEVT_MOUSEWHEEL, wheel_to_map);

    auto* scroll_host = new wxPanel(m_focus_body);
    scroll_host->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
    scroll_host->SetMinSize(wxSize(-1, FromDIP(18)));
    m_focus_map_scroll = new wxScrollBar(scroll_host, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSB_HORIZONTAL);
    auto* scroll_sizer = new wxBoxSizer(wxVERTICAL);
    scroll_sizer->Add(m_focus_map_scroll, 1, wxEXPAND);
    scroll_host->SetSizer(scroll_sizer);
    scroll_host->Hide();
    body_sizer->Add(scroll_host, 0, wxEXPAND | wxTOP, FromDIP(2));
    auto on_scroll = [this](wxScrollEvent& event) {
        SetFocusMapScroll(event.GetPosition());
        event.Skip();
    };
    m_focus_map_scroll->Bind(wxEVT_SCROLL_THUMBTRACK, on_scroll);
    m_focus_map_scroll->Bind(wxEVT_SCROLL_THUMBRELEASE, on_scroll);
    m_focus_map_scroll->Bind(wxEVT_SCROLL_LINEUP, on_scroll);
    m_focus_map_scroll->Bind(wxEVT_SCROLL_LINEDOWN, on_scroll);
    m_focus_map_scroll->Bind(wxEVT_SCROLL_PAGEUP, on_scroll);
    m_focus_map_scroll->Bind(wxEVT_SCROLL_PAGEDOWN, on_scroll);
    m_focus_map_scroll->Hide();

    body_sizer->AddSpacer(FromDIP(6));
    m_focus_body->SetSizer(body_sizer);
    m_sizer_ams_items->Add(m_focus_body, 0, wxALIGN_CENTER);

    auto add_detail_item = [this](AMSinfo info, const wxString& header) {
        auto* item = new AmsItem(m_focus_map_content, info, info.ams_type, AMSPanelPos::SINGLE_PANEL, header);
        item->Hide();
        auto bind_wheel = [this](auto&& self, wxWindow* window) -> void {
            if (!window)
                return;
            window->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& event) { OnFocusMapWheel(event); });
            for (wxWindow* child : window->GetChildren())
                self(self, child);
        };
        bind_wheel(bind_wheel, item);
        m_ams_item_list[info.ams_id] = item;
    };
    for (const AMSinfo& info : m_ams_info)
        add_detail_item(info, FocusUnitHeader(info));
    for (const auto& info : m_ext_info)
        add_detail_item(info, wxString());

    RefreshFocusView(obj);
    m_amswin->Layout();
    m_amswin->Fit();
}

void AMSControl::SetFocusMapScroll(int x)
{
    const int max_scroll = std::max(0, m_focus_content_width - m_focus_view_width);
    m_focus_map_scroll_x = std::clamp(x, 0, max_scroll);
    if (m_focus_map_content)
        m_focus_map_content->Move(-m_focus_map_scroll_x, 0);
    if (m_focus_map_scroll && m_focus_map_scroll->IsShown() &&
        m_focus_map_scroll->GetThumbPosition() != m_focus_map_scroll_x)
        m_focus_map_scroll->SetThumbPosition(m_focus_map_scroll_x);
}

void AMSControl::OnFocusMapWheel(wxMouseEvent& event)
{
    const int max_scroll = std::max(0, m_focus_content_width - m_focus_view_width);
    const int delta = event.GetWheelDelta();
    const int rotation = event.GetWheelRotation();
    const bool horizontal = event.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL || event.ShiftDown();
    if (!horizontal || max_scroll <= 0 || delta == 0 || rotation == 0) {
        event.Skip();
        return;
    }
    const int step = static_cast<int>(std::lround(static_cast<double>(FromDIP(48)) * rotation / delta));
    SetFocusMapScroll(m_focus_map_scroll_x - step);
}

void AMSControl::LayoutFocusMap()
{
    if (!m_focus_map || !m_focus_map_content || !m_focus_wires || !m_focus_tools)
        return;
    const int view_w = FromDIP(548);
    const int tool_h = m_focus_tools->CellHeight();
    const int gap = FromDIP(8);
    const bool has_units = !m_ams_info.empty();

    MachineObject* obj = focus_machine();
    const auto display_rank = [obj](int tool) {
        if (!obj || tool < 0)
            return tool;
        const int index = obj->display_index_for_device_tool(tool);
        return index >= 0 ? index : tool;
    };
    const auto unit_sort_key = [this, &display_rank](const AMSinfo& info) {
        const std::vector<int> reach = FocusUnitReach(info);
        if (reach.empty())
            return std::pair<int, int>{ std::numeric_limits<int>::max(), std::numeric_limits<int>::max() };
        int first = std::numeric_limits<int>::max();
        int last  = std::numeric_limits<int>::min();
        for (int tool : reach) {
            const int rank = display_rank(tool);
            first = std::min(first, rank);
            last  = std::max(last, rank);
        }
        return std::pair<int, int>{ first, last };
    };

    struct RowEntry
    {
        AmsItem*        item;
        const AMSinfo*  info;
        bool            external;
        std::pair<int, int> sort_key;
    };
    std::vector<RowEntry> entries;
    if (has_units) {
        for (const AMSinfo& info : m_ams_info)
            if (AmsItem* item = find_item(info.ams_id))
                entries.push_back({ item, &info, false, unit_sort_key(info) });
        for (const AMSinfo& info : m_ext_info) {
            if (AmsItem* item = find_item(info.ams_id)) {
                const int rank = info.nozzle_id >= 0 ? display_rank(info.nozzle_id) : std::numeric_limits<int>::max();
                entries.push_back({ item, &info, true, { rank, rank } });
            }
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [](const RowEntry& a, const RowEntry& b) {
                             if (a.sort_key != b.sort_key)
                                 return a.sort_key < b.sort_key;
                             return a.external && !b.external;
                         });
        // Each tool's external holder sits left of the AMS unit it shares that tool with.
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const RowEntry& entry = entries[i];
            if (!entry.external || !entry.info || entry.info->nozzle_id < 0)
                continue;
            std::size_t first_unit = entries.size();
            for (std::size_t j = 0; j < entries.size(); ++j) {
                if (entries[j].external || !entries[j].info)
                    continue;
                if (has_tool(FocusUnitReach(*entries[j].info), entry.info->nozzle_id)) {
                    first_unit = j;
                    break;
                }
            }
            if (first_unit < i) {
                const RowEntry moved = entry;
                entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
                entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(first_unit), moved);
                --i;
            }
        }
    } else {
        for (const AMSinfo& info : m_ext_info)
            if (AmsItem* item = find_item(info.ams_id)) {
                const int rank = info.nozzle_id >= 0 ? display_rank(info.nozzle_id) : std::numeric_limits<int>::max();
                entries.push_back({ item, &info, true, { rank, rank } });
            }
    }

    std::vector<AmsItem*> row;
    row.reserve(entries.size());
    for (const RowEntry& entry : entries)
        row.push_back(entry.item);
    for (auto& entry : m_ams_item_list) {
        AmsItem* item = entry.second;
        if (!item)
            continue;
        const bool visible = std::find(row.begin(), row.end(), item) != row.end();
        if (item->IsShown() != visible)
            item->Show(visible);
    }

    const auto item_size = [this](AmsItem* item) {
        const wxSize min = item->GetMinSize();
        return wxSize(min.x > 0 ? min.x : FromDIP(264), min.y > 0 ? min.y : FromDIP(174));
    };
    int total_w = 0;
    int item_h = 0;
    for (AmsItem* item : row) {
        const wxSize size = item_size(item);
        total_w += size.x + (total_w > 0 ? gap : 0);
        item_h = std::max(item_h, size.y);
    }
    if (item_h <= 0)
        item_h = FromDIP(174);
    const int row_x = total_w < view_w ? (view_w - total_w) / 2 : 0;

    std::vector<int> item_xs(row.size(), 0);
    std::vector<int> item_centers(row.size(), 0);
    int next_x = row_x;
    for (std::size_t i = 0; i < row.size(); ++i) {
        const int w = item_size(row[i]).x;
        item_xs[i] = next_x;
        item_centers[i] = next_x + w / 2;
        next_x += w + gap;
    }

    std::vector<int> tool_centers;
    if (has_units && !m_focus_tool_cells.empty() && !row.empty()) {
        std::vector<std::vector<int>> reaches(row.size());
        for (std::size_t i = 0; i < row.size(); ++i) {
            const AMSinfo* info = FindFocusInfo(row[i]->get_ams_id());
            // A holder sharing its tool with an AMS unit is an extra source; the unit stays the
            // tool's aligned source and the holder sits left of it.
            if (info && is_focus_external_info(info->ams_id) && info->nozzle_id >= 0 &&
                FocusToolCoveredByUnit(info->nozzle_id))
                continue;
            if (info)
                reaches[i] = FocusUnitReach(*info);
        }
        bool all_dedicated = true;
        tool_centers.resize(m_focus_tool_cells.size(), -1);
        for (std::size_t cell_idx = 0; cell_idx < m_focus_tool_cells.size() && all_dedicated; ++cell_idx) {
            const int tool = m_focus_tool_cells[cell_idx].tool;
            if (tool < 0) {
                all_dedicated = false;
                break;
            }
            int source_index = -1;
            for (std::size_t i = 0; i < reaches.size(); ++i) {
                if (!has_tool(reaches[i], tool))
                    continue;
                if (reaches[i].size() != 1 || source_index >= 0) {
                    all_dedicated = false;
                    break;
                }
                source_index = static_cast<int>(i);
            }
            if (!all_dedicated || source_index < 0) {
                all_dedicated = false;
                break;
            }
            tool_centers[cell_idx] = item_centers[static_cast<std::size_t>(source_index)];
        }
        if (!all_dedicated)
            tool_centers.clear();
    }
    const bool dedicated = !tool_centers.empty();
    bool all_wires_aligned = dedicated;
    if (all_wires_aligned) {
        for (std::size_t i = 0; i < row.size() && all_wires_aligned; ++i) {
            const AMSinfo* info = FindFocusInfo(row[i]->get_ams_id());
            if (!info)
                continue;
            for (int tool : FocusUnitReach(*info)) {
                int target_x = -1;
                for (std::size_t cell_idx = 0; cell_idx < m_focus_tool_cells.size(); ++cell_idx) {
                    if (m_focus_tool_cells[cell_idx].tool == tool && cell_idx < tool_centers.size()) {
                        target_x = tool_centers[cell_idx];
                        break;
                    }
                }
                if (target_x != item_centers[i]) {
                    all_wires_aligned = false;
                    break;
                }
            }
        }
    }
    m_focus_tools->SetToolCenters(std::move(tool_centers));
    const int wire_h = all_wires_aligned
        ? FromDIP(8)
        : FromDIP(std::clamp(8 + static_cast<int>(row.size()) * 5, 24, 72));

    const int tools_w = m_focus_tools->ContentWidth();
    const int content_w = std::max(view_w, std::max(row_x + total_w, tools_w));
    const int content_h = item_h + wire_h + tool_h;
    m_focus_content_width = content_w;
    m_focus_view_width = view_w;
    m_focus_map_content->SetSize(content_w, content_h);
    m_focus_wires->SetSize(0, item_h, content_w, wire_h);
    m_focus_tools->SetSize(0, item_h + wire_h, content_w, tool_h);
    m_focus_tools->Relayout();
    const auto holder_count_for_tool = [this](int tool) {
        return static_cast<int>(std::count_if(m_ext_info.begin(), m_ext_info.end(),
                                               [tool](const AMSinfo& info) { return info.nozzle_id == tool; }));
    };
    for (std::size_t i = 0; i < row.size(); ++i) {
        AmsItem* item = row[i];
        const int w = item_size(item).x;
        int item_x = item_xs[i];
        if (!has_units) {
            const AMSinfo* info = FindFocusInfo(item->get_ams_id());
            int center_x = 0;
            if (info && info->nozzle_id >= 0 && holder_count_for_tool(info->nozzle_id) == 1 &&
                m_focus_tools->ToolCenterInClient(info->nozzle_id, center_x))
                item_x = std::clamp(center_x - w / 2, 0, std::max(0, content_w - w));
        }
        // External cards have no unit header; offset them so their tiles sit level with unit lanes.
        const int head_top = has_units && is_focus_external_info(item->get_ams_id()) ? FromDIP(30) : 0;
        item->SetPosition(wxPoint(item_x, head_top));
        item->SetSize(w, item_h - head_top);
        item->Layout();
    }
    if (m_focus_map->GetMinSize() != wxSize(view_w, content_h)) {
        m_focus_map->SetMinSize(wxSize(view_w, content_h));
        if (m_focus_body)
            m_focus_body->Layout();
    }
    if (m_focus_map_scroll) {
        const int max_scroll = std::max(0, content_w - view_w);
        m_focus_map_scroll_x = std::clamp(m_focus_map_scroll_x, 0, max_scroll);
        const bool need_scroll = max_scroll > 0;
        if (need_scroll) {
            m_focus_map_scroll->SetScrollbar(m_focus_map_scroll_x, view_w, content_w, view_w, true);
            m_focus_map_scroll->Show();
        } else {
            m_focus_map_scroll_x = 0;
            m_focus_map_scroll->Hide();
        }
        if (wxWindow* host = m_focus_map_scroll->GetParent()) {
            if (host->IsShown() != need_scroll) {
                host->Show(need_scroll);
                if (m_focus_body)
                    m_focus_body->Layout();
            }
            if (need_scroll)
                host->Layout();
        }
    }
    m_focus_map_content->Move(-m_focus_map_scroll_x, 0);
    RefreshFocusWires();
    m_focus_map_content->Refresh();
}

void AMSControl::RefreshFocusRail()
{
    if (!m_focus_tools)
        return;
    if (m_focus_rail_target != m_selected_tool) {
        m_focus_rail_target = m_selected_tool;
        m_focus_tools->SetTools(m_focus_tool_cells, m_selected_tool);
        LayoutFocusMap();
        return;
    }
    RefreshFocusWires();
}

void AMSControl::RefreshFocusWires()
{
    if (!m_focus_wires || !m_focus_tools)
        return;
    std::vector<FocusWire> wires;
    std::vector<FocusToolWire> stubs;
    std::map<int, int> enter_left_rank;
    const bool dark = wxGetApp().dark_mode();
    MachineObject* obj = focus_machine();
    DevExtderSystem* ext_sys = obj ? obj->GetExtderSystem() : nullptr;

    auto add_wires = [&](const AMSinfo& info, bool external) {
        AmsItem* item = find_item(info.ams_id);
        if (!item || !item->IsShown())
            return;
        const int from_x = item->GetPosition().x + item->GetSize().x / 2;
        const std::string selected_lane = info.ams_id == m_focus_unit_ams ? item->GetCurrentCan() : std::string();
        const std::vector<int> selected_reach = selected_lane.empty() ? std::vector<int>{} : FocusLaneReach(info.ams_id, selected_lane);
        wxColour ext_colour;
        bool ext_loaded = false;
        if (external) {
            const Caninfo* can = info.cans.empty() ? nullptr : &info.cans.front();
            const bool empty = !can || can->is_empty || can->material_state == AMSCanType::AMS_CAN_TYPE_EMPTY ||
                               can->material_state == AMSCanType::AMS_CAN_TYPE_NONE;
            ext_colour = empty ? AMS_CONTROL_GRAY500 : can->material_colour;
            if (!dark && ext_colour.GetLuminance() > 0.9)
                ext_colour = AMS_CONTROL_GRAY500;
            ext_loaded = external_loaded(ext_sys, info.ams_id, info.nozzle_id);
        }
        bool ext_active = false;
        for (int tool : FocusUnitReach(info)) {
            const bool enter_left = external && FocusToolCoveredByUnit(tool);
            int x = 0;
            if (enter_left) {
                wxRect icon;
                if (!m_focus_tools->ToolIconRectInClient(tool, icon))
                    continue;
                x = icon.x - FromDIP(8) * (++enter_left_rank[tool]);
            } else if (!m_focus_tools->ToolCenterInClient(tool, x)) {
                continue;
            }
            const bool active = !selected_lane.empty() && tool == m_selected_tool && has_tool(selected_reach, tool);
            ext_active = ext_active || active;
            FocusWireStyle style;
            if (external)
                style = { !ext_loaded, ext_colour };
            else
                style.colour = internal_loaded_colour(ext_sys, info, tool, dark);
            FocusWire wire;
            wire.from_x = from_x;
            wire.x = x;
            wire.active = active;
            wire.style = style;
            wire.tool = tool;
            wire.enter_left = enter_left;
            wires.push_back(wire);
        }
        if (external) {
            wxColour road_colour = ext_active ? AMS_CONTROL_BRAND_COLOUR : ext_colour;
            if (!ext_active && m_selected_tool >= 0 && info.nozzle_id >= 0 && info.nozzle_id != m_selected_tool)
                road_colour = StateColor::BlendColour(road_colour, StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR), 0.2);
            item->SetExternalRoadStyle(road_colour, !ext_active && !ext_loaded);
        }
    };
    for (const AMSinfo& info : m_ams_info)
        add_wires(info, false);
    for (const AMSinfo& info : m_ext_info)
        add_wires(info, true);

    // Remaining wires feeding the same tool enter separate points on its top edge.
    std::map<int, std::vector<FocusWire*>> top_wires;
    for (FocusWire& wire : wires)
        if (!wire.enter_left && wire.tool >= 0)
            top_wires[wire.tool].push_back(&wire);
    const int max_off = FromDIP(16);
    for (auto& [tool, group] : top_wires) {
        if (group.size() < 2)
            continue;
        int center = 0;
        if (!m_focus_tools->ToolCenterInClient(tool, center))
            continue;
        int left_count = 0;
        int right_count = 0;
        for (const FocusWire* wire : group) {
            if (wire->from_x < center)
                ++left_count;
            else if (wire->from_x > center)
                ++right_count;
        }
        int left_rank = 0;
        int right_rank = 0;
        for (FocusWire* wire : group) {
            if (wire->from_x < center)
                wire->x = center - (max_off * ++left_rank) / (left_count + 1);
            else if (wire->from_x > center)
                wire->x = center + (max_off * ++right_rank) / (right_count + 1);
        }
    }
    for (const FocusWire& wire : wires) {
        if (wire.tool < 0)
            continue;
        stubs.push_back({ wire.tool, wire.active, wire.style, wire.x, wire.enter_left });
    }
    m_focus_tools->SetWireStubs(std::move(stubs));
    m_focus_wires->SetWires(std::move(wires), AMS_CONTROL_BRAND_COLOUR, m_selected_tool);
}

void AMSControl::RefreshFocusView(MachineObject* obj)
{
    if (!m_focus_body || !m_focus_tools)
        return;
    if (!obj) {
        DeviceManager* dev = wxTheApp ? GUI::wxGetApp().getDeviceManager() : nullptr;
        obj = dev ? dev->get_selected_machine() : nullptr;
    }
    m_focus_machine = obj;

    for (const AMSinfo& info : m_ams_info) {
        if (AmsItem* item = find_item(info.ams_id))
            item->set_header_text(FocusUnitHeader(info));
    }

    // Tool rail cells.
    std::vector<int> tool_ids;
    std::vector<FocusToolCell> cells;
    DevExtderSystem* ext_sys = obj ? obj->GetExtderSystem() : nullptr;
    const int tool_count = ext_sys ? ext_sys->GetTotalExtderCount() : std::max(0, m_total_ext_count);
    std::vector<int> tool_order;
    if (ext_sys && obj) {
        for (int i = 0; i < tool_count; ++i) {
            const int tool = obj->device_tool_for_display_index(i);
            if (tool >= 0)
                tool_order.push_back(tool);
        }
    }
    if (tool_order.empty()) {
        for (int i = 0; i < tool_count; ++i)
            tool_order.push_back(i);
    }
    for (int i = 0; i < static_cast<int>(tool_order.size()); ++i) {
        const int tool = tool_order[static_cast<size_t>(i)];
        FocusToolCell cell;
        cell.tool = tool;
        cell.label = tool >= 0 ? MachineObject::tool_display_name(tool) : wxString::Format(_L("T%d"), i + 1);
        if (tool >= 0) {
            if (has_tool(tool_ids, tool))
                continue;
            tool_ids.push_back(tool);
            if (ext_sys)
                cell.current = ext_sys->GetCurrentExtderId() == tool;
        }
        cells.push_back(std::move(cell));
    }

    const bool tool_cells_changed = cells != m_focus_tool_cells;
    if (tool_cells_changed)
        m_focus_tool_cells = std::move(cells);

    if (tool_ids.empty()) {
        m_selected_tool = -1;
    } else if (!has_tool(tool_ids, m_selected_tool)) {
        int preferred = ext_sys ? ext_sys->GetCurrentExtderId() : -1;
        if (!has_tool(tool_ids, preferred))
            preferred = tool_ids.front();
        m_selected_tool = preferred;
    }

    const auto loaded = FocusLoadedSourceForTool(m_selected_tool, obj);

    // Keep the focused source valid.
    if (FindFocusInfo(m_focus_unit_ams) == nullptr)
        m_focus_unit_ams.clear();
    if (m_focus_unit_ams.empty()) {
        if (loaded.first)
            m_focus_unit_ams = loaded.first->ams_id;
        if (m_focus_unit_ams.empty())
            m_focus_unit_ams = FocusUnitForTool(m_selected_tool);
        if (m_focus_unit_ams.empty()) {
            if (!m_ams_info.empty()) {
                m_focus_unit_ams = m_ams_info.front().ams_id;
            } else if (!m_ext_info.empty()) {
                const std::string ext_ams = FocusExtAmsForTool(m_selected_tool);
                const AMSinfo* chosen = ext_ams.empty() ? nullptr : FindFocusInfo(ext_ams);
                if (!chosen)
                    chosen = &m_ext_info.front();
                m_focus_unit_ams = chosen->ams_id;
            }
        }
    }

    // Start with the active tool's loaded lane selected, matching a click on that tool.
    if (m_selected_tool >= 0) {
        const AMSinfo* info = loaded.first ? loaded.first : FindFocusInfo(m_focus_unit_ams);
        AmsItem* item = info ? find_item(info->ams_id) : nullptr;
        if (item && item->GetCurrentCan().empty()) {
            if (!loaded.second.empty()) {
                m_focus_unit_ams = info->ams_id;
                item->SelectCan(loaded.second);
            } else if (is_focus_external_info(info->ams_id)) {
                select_first_can(item);
            }
        }
    }

    if (tool_cells_changed)
        m_focus_rail_target = -2;
    LayoutFocusMap();
    RefreshFocusRail();
    m_focus_body->Layout();
}

void AMSControl::FocusAms(const std::string& ams_id)
{
    m_focus_unit_ams = ams_id;
    RefreshFocusWires();
}

bool AMSControl::focus_is_external() const
{
    return is_focus_external_info(m_focus_unit_ams);
}

void AMSControl::UpdateFocusTargetFromLane(const std::string& ams_id, const std::string& slot_id)
{
    std::vector<int> reach = FocusLaneReach(ams_id, slot_id);
    if (reach.empty())
        return;
    if (is_focus_external_info(ams_id) || reach.size() == 1) {
        m_selected_tool = reach.front();
        return;
    }
    if (!has_tool(reach, m_selected_tool)) {
        if (const AMSinfo* info = FindFocusInfo(ams_id); info && info->routed_tool &&
            has_tool(reach, *info->routed_tool))
            m_selected_tool = *info->routed_tool;
        else
            m_selected_tool = reach.front();
    }
}

void AMSControl::OnFocusToolSelected(int tool)
{
    if (tool < 0)
        return;
    m_selected_tool = tool;
    const auto loaded = FocusLoadedSourceForTool(tool, focus_machine());
    if (loaded.first) {
        if (m_focus_unit_ams != loaded.first->ams_id)
            FocusAms(loaded.first->ams_id);
        if (AmsItem* item = find_item(loaded.first->ams_id)) {
            if (item->GetCurrentCan() != loaded.second)
                item->SelectCan(loaded.second);
        }
    } else {
        bool keep_focus = false;
        if (const AMSinfo* info = FindFocusInfo(m_focus_unit_ams)) {
            const std::vector<int> reach = FocusUnitReach(*info);
            keep_focus = has_tool(reach, tool);
        }
        if (!keep_focus) {
            const std::string chosen = FocusUnitForTool(tool);
            if (!chosen.empty()) {
                FocusAms(chosen);
            } else {
                const std::string ext_ams = FocusExtAmsForTool(tool);
                if (!ext_ams.empty())
                    FocusAms(ext_ams);
            }
        }
        if (const AMSinfo* info = FindFocusInfo(m_focus_unit_ams)) {
            AmsItem* item = find_item(info->ams_id);
            const std::string current_can = item ? item->GetCurrentCan() : std::string();
            const std::vector<int> current_reach = current_can.empty() ? std::vector<int>{} : FocusLaneReach(info->ams_id, current_can);
            const bool keep_lane = !current_can.empty() && has_tool(current_reach, tool);
            if (!keep_lane) {
                if (is_focus_external_info(info->ams_id)) {
                    select_first_can(item);
                } else {
                    std::string lane_id;
                    for (const Caninfo& can : info->cans) {
                        const std::vector<int> tools = info->can_tools(can);
                        if (has_tool(tools, tool)) {
                            lane_id = can.can_id;
                            break;
                        }
                    }
                    if (lane_id.empty()) {
                        for (int slot = 0; slot < static_cast<int>(info->lane_tools.size()); ++slot) {
                            const auto& tools = info->lane_tools[static_cast<size_t>(slot)];
                            if (has_tool(tools, tool)) {
                                lane_id = std::to_string(slot);
                                break;
                            }
                        }
                    }
                    if (item) {
                        if (!lane_id.empty())
                            item->SelectCan(lane_id);
                        else
                            item->ClearSelection();
                    }
                }
            }
        }
    }
    RefreshFocusRail();
    post_event(SimpleEvent(EVT_AMS_SWITCH));
}

void AMSControl::Reset()
{
    m_ams_info.clear();
    m_ext_info.clear();
    m_dev_id.clear();
    ClearAms();

    Layout();
}

void AMSControl::show_auto_refill(bool show)
{
    if (m_button_auto_refill->IsShown() == show)
    {
        return;
    }

    m_button_auto_refill->Show(show);
    m_amswin->Layout();
    m_amswin->Fit();
}

void AMSControl::enable_ams_setting(bool en)
{
    m_button_ams_setting->Enable(en);
}

void AMSControl::show_vams_kn_value(bool show)
{
    //m_vams_lib->show_kn_value(show);
}

// same dialog as the AMS 2 Pro / AMS HT humidity button; only opens it, sends nothing
void AMSControl::ShowAmsDryControl(const std::string& ams_id)
{
    if (!m_ams_dry_ctr_win || m_ams_dry_ctr_win->IsShown()) return;
    m_ams_dry_ctr_win->set_ams_id(ams_id);
    m_ams_dry_ctr_win->CenterOnParent();
    m_ams_dry_ctr_win->ShowModal();
}

void AMSControl::UpdateAmsDryControl(MachineObject* obj)
{
    if (!m_ams_dry_ctr_win->IsShown()) {
        return;
    }

    if (!obj || !obj->GetFilaSystem()) {
        m_ams_dry_ctr_win->Close();
        return;
    }

    std::weak_ptr<DevFilaSystem> weak_fila_system = obj->GetFilaSystem();

    if (auto locaked_fila_system = weak_fila_system.lock()) {
        m_ams_dry_ctr_win->update(locaked_fila_system, obj);
    } else {
        m_ams_dry_ctr_win->Close();
        return;
    }
}

std::vector<AMSinfo> AMSControl::GenerateSimulateData() {
    auto caninfo0_0 = Caninfo{ "0", (""), *wxRED, AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo0_1 = Caninfo{ "1", (""), *wxGREEN, AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo0_2 = Caninfo{ "2", (""), *wxBLUE, AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo0_3 = Caninfo{ "3", (""), *wxYELLOW, AMSCanType::AMS_CAN_TYPE_VIRTUAL };

    auto caninfo1_0 = Caninfo{ "0", (""), wxColour(255, 255, 0), AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo1_1 = Caninfo{ "1", (""), wxColour(255, 0, 255), AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo1_2 = Caninfo{ "2", (""), wxColour(0, 255, 255), AMSCanType::AMS_CAN_TYPE_VIRTUAL };
    auto caninfo1_3 = Caninfo{ "3", (""), wxColour(200, 80, 150), AMSCanType::AMS_CAN_TYPE_VIRTUAL };

    AMSinfo                        ams1 = AMSinfo{ "0", std::vector<Caninfo>{caninfo0_0, caninfo0_1, caninfo0_2, caninfo0_3}, 0 };
    AMSinfo                        ams2 = AMSinfo{ "1", std::vector<Caninfo>{caninfo0_0, caninfo0_1, caninfo0_2, caninfo0_3}, 0 };
    AMSinfo                        ams3 = AMSinfo{ "2", std::vector<Caninfo>{caninfo0_0, caninfo0_1, caninfo0_2, caninfo0_3}, 0 };
    AMSinfo                        ams4 = AMSinfo{ "3", std::vector<Caninfo>{caninfo0_0, caninfo0_1, caninfo0_2, caninfo0_3}, 0 };

    AMSinfo                        singleams1 = AMSinfo{ "0", std::vector<Caninfo>{caninfo0_0}, 0 };
    AMSinfo                        singleams2 = AMSinfo{ "1", std::vector<Caninfo>{caninfo0_0}, 0 };
    AMSinfo                        singleams3 = AMSinfo{ "2", std::vector<Caninfo>{caninfo0_0}, 0 };
    AMSinfo                        singleams4 = AMSinfo{ "3", std::vector<Caninfo>{caninfo0_0}, 0 };
    singleams1.ams_type = AMSModel::N3S_AMS;
    singleams2.ams_type = AMSModel::N3S_AMS;
    singleams3.ams_type = AMSModel::N3S_AMS;
    singleams4.ams_type = AMSModel::N3S_AMS;

    AMSinfo                        ams5 = AMSinfo{ "4", std::vector<Caninfo>{caninfo1_0, caninfo1_1, caninfo1_2, caninfo1_3}, 1 };
    AMSinfo                        ams6 = AMSinfo{ "5", std::vector<Caninfo>{caninfo1_0, caninfo1_1, caninfo1_2, caninfo1_3}, 1 };
    AMSinfo                        ams7 = AMSinfo{ "6", std::vector<Caninfo>{caninfo1_0, caninfo1_1, caninfo1_2, caninfo1_3}, 1 };
    AMSinfo                        ams8 = AMSinfo{ "7", std::vector<Caninfo>{caninfo1_0, caninfo1_1, caninfo1_2, caninfo1_3}, 1 };

    AMSinfo                        singleams5 = AMSinfo{ "4", std::vector<Caninfo>{caninfo1_0}, 1 };
    AMSinfo                        singleams6 = AMSinfo{ "5", std::vector<Caninfo>{caninfo1_0}, 1 };
    AMSinfo                        singleams7 = AMSinfo{ "6", std::vector<Caninfo>{caninfo1_0}, 1 };
    AMSinfo                        singleams8 = AMSinfo{ "7", std::vector<Caninfo>{caninfo1_0}, 1 };
    AMSinfo                        singleams9 = AMSinfo{ "8", std::vector<Caninfo>{caninfo1_0}, 1 };
    singleams5.ams_type = AMSModel::N3S_AMS;
    singleams6.ams_type = AMSModel::N3S_AMS;
    singleams7.ams_type = AMSModel::N3S_AMS;
    singleams8.ams_type = AMSModel::N3S_AMS;
    singleams9.ams_type = AMSModel::N3S_AMS;

    ams3.current_can_id = "2";
    ams3.current_step = AMSPassRoadSTEP::AMS_ROAD_STEP_COMBO_LOAD_STEP2;
    ams5.current_can_id = "2";
    ams5.current_step = AMSPassRoadSTEP::AMS_ROAD_STEP_COMBO_LOAD_STEP2;
    std::vector<AMSinfo>generic_ams = { ams1, ams2, ams3, ams4, ams5, ams6, ams7, ams8 };
    std::vector<AMSinfo>single_ams = { singleams1, singleams2, singleams3, singleams4, singleams5, singleams6, singleams7, singleams8, singleams9 };
    std::vector<AMSinfo>ams_info = { ams1, singleams2, ams3, singleams4, ams5, singleams6, ams7, singleams8, singleams9 };
    return ams_info;
}


void AMSControl::UpdateAms(const std::string   &series_name,
                           const std::string   &printer_type,
                           std::vector<AMSinfo> ams_info,
                           std::vector<AMSinfo> ext_info,
                           DevExtderSystem           data,
                           std::string          dev_id,
                           MachineObject*       obj,
                           bool                 is_reset,
                           bool                 test)
{
    if (!test){
        // update item
        bool fresh = false;

        const bool was_opcp = m_is_opcp;
        m_is_opcp = obj && obj->is_opcp();
        if (was_opcp != m_is_opcp)
            fresh = true;

        // basic check
        if (m_ams_info.size() == ams_info.size() && m_total_ext_count == data.GetTotalExtderCount() && m_dev_id == dev_id && m_ext_info.size() == ext_info.size())
        {
            for (int i = 0; i < m_ams_info.size(); i++){
                if (m_ams_info[i].ams_id != ams_info[i].ams_id){
                    fresh = true;
                }

                // Orca: rebuild when the panel assignment changes; inlet-aware so a Filament Track Switch
                // re-plug (same pinned nozzle_id, different inlet) still refreshes placement.
                if (m_ams_info[i].routes_to_main_extruder() != ams_info[i].routes_to_main_extruder()) {
                    fresh = true;
                }
                if (m_ams_info[i].nozzle_id != ams_info[i].nozzle_id) {
                    fresh = true;
                }
                if (!m_ams_info[i].same_slots(ams_info[i]) ||
                    m_ams_info[i].ams_type != ams_info[i].ams_type ||
                    m_ams_info[i].lane_count != ams_info[i].lane_count ||
                    m_ams_info[i].lane_tools != ams_info[i].lane_tools ||
                    m_ams_info[i].feeds != ams_info[i].feeds ||
                    m_ams_info[i].routed_tool != ams_info[i].routed_tool ||
                    m_ams_info[i].display_name != ams_info[i].display_name) {
                    fresh = true;
                }
                // rack AMS (ZMULTI) items are laid out from their slot count: rebuild when type or slot count changes
                if ((is_rack_ams_model(m_ams_info[i].ams_type) || is_rack_ams_model(ams_info[i].ams_type)) &&
                    (m_ams_info[i].ams_type != ams_info[i].ams_type || m_ams_info[i].cans.size() != ams_info[i].cans.size())) {
                    fresh = true;
                }
            }

            for (int i = 0; i < static_cast<int>(m_ext_info.size()); ++i) {
                if (m_ext_info[i].ams_id != ext_info[i].ams_id ||
                    m_ext_info[i].nozzle_id != ext_info[i].nozzle_id ||
                    m_ext_info[i].ext_type != ext_info[i].ext_type) {
                    fresh = true;
                }
            }
        }
        else{
            fresh = true;
        }

        m_ams_info.clear();
        m_ams_info = ams_info;
        m_total_ext_count = data.GetTotalExtderCount();
        m_ext_info.clear();
        m_ext_info = ext_info;
        m_dev_id = dev_id;
        if (fresh){
            ClearAms();
            CreateFocusView(obj);
            SetSize(wxSize(FromDIP(578), -1));
            SetMinSize(wxSize(FromDIP(578), -1));
            Layout();
        }
        // update cans

        for (auto ams_item : m_ams_item_list) {
            if (ams_item.second == nullptr){
                continue;
            }
            std::string ams_id = ams_item.second->get_ams_id();
            AmsItem* cans = ams_item.second;
            // Orca: pick the source list by membership, not by the fixed 255/254 pair, so every
            // external slot of a generic printer (255, 254, 253, ...) is refreshed from m_ext_info.
            const auto ext_it = std::find_if(m_ext_info.begin(), m_ext_info.end(),
                                             [&ams_id](const AMSinfo& info) { return info.ams_id == ams_id; });
            const auto& source = ext_it != m_ext_info.end() ? m_ext_info : m_ams_info;
            for (const auto& ifo : source) {
                if (ifo.ams_id == ams_id) {
                    cans->UpdateInfo(ifo);
                    cans->show_sn_value(m_ams_model == AMSModel::AMS_LITE ? false : true);
                }
            }
        }

        // 2D mode (laser/cut) makes every spool view-only: show the read-only (eye) icon while the spool
        // stays clickable to open the read-only filament dialog.
        // Orca: gated on the device mode via MachineObject::is_fdm_type(); obj is null for callers that do
        // not supply it, leaving spools editable.
        const bool view_only = obj && !obj->is_fdm_type();
        for (auto ams_item : m_ams_item_list) {
            if (ams_item.second == nullptr) { continue; }
            for (auto lib_it : ams_item.second->get_can_lib_list()) {
                if (lib_it.second) { lib_it.second->set_view_only(view_only); }
            }
        }

    }
    RefreshFocusView(obj);

    /*update humidity popup*/
    if (m_percent_humidity_dry_popup->IsShown())
    {
        std::string target_id = m_percent_humidity_dry_popup->get_owner_ams_id();
        for (const auto& the_info : ams_info)
        {
            if (target_id == the_info.ams_id)
            {
                uiAmsHumidityInfo humidity_info;
                humidity_info.ams_id = the_info.ams_id;
                humidity_info.humidity_display_idx = the_info.get_humidity_display_idx();
                humidity_info.humidity_percent = the_info.humidity_raw;
                humidity_info.left_dry_time = the_info.left_dray_time;
                humidity_info.current_temperature = the_info.current_temperature;
                m_percent_humidity_dry_popup->UpdateInfo(&humidity_info);
                break;
            }
        }
    }

    /*update switch status*/
    // Orca: inert on any printer without a Filament Track Switch — install is false, so the banner is
    // never materialized, the glyph stays hidden, and every ShowRoad(true) below is a no-op.
    const auto [install, ready] = isFilaSwitchReady();
    show_switcher_status(install && (!ready));
    bool isShow = install && m_total_ext_count >= 2;
    if (m_switcher->IsShown() != isShow)
    {
        m_switcher->Show(isShow);
        m_sizer_body->Layout();
        m_sizer_body->Fit(this);
        this->Layout();
        this->Refresh(true);
        this->Update();
    }

    /*update ext road visibility when fila switch installed*/
    bool road_visibility_changed = false;
    for (auto& [ams_id, ams_item] : m_ams_item_list) {
        if (!ams_item) continue;
        // Orca: drop the external-spool road (AMSModel::EXT_AMS) while the switch routes all filament.
        const bool should_show_road = !(install && ams_item->get_ams_model() == AMSModel::EXT_AMS);
        if (ams_item->ShowRoad(should_show_road)) { road_visibility_changed = true; }
    }
    if (road_visibility_changed) { m_amswin->Layout(); }
}

void AMSControl::SelectSlot(const std::string& ams_id, const std::string& slot_id, int tool)
{
    if (tool >= 0)
        m_selected_tool = tool;
    AmsItem* item = ams_id.empty() ? nullptr : find_item(ams_id);
    if (!item) {
        if (tool >= 0)
            OnFocusToolSelected(tool);
        return;
    }
    FocusAms(ams_id);
    if (!slot_id.empty())
        item->SelectCan(slot_id);
    RefreshFocusRail();
    post_event(SimpleEvent(EVT_AMS_SWITCH));
}

void AMSControl::SwitchAms(std::string ams_id)
{
    AmsItem* item = find_item(ams_id);
    if (!item)
        return;
    FocusAms(ams_id);
    if (focus_is_external())
        select_first_can(item);
    if (const AMSinfo* info = FindFocusInfo(ams_id)) {
        const std::vector<int> reach = FocusUnitReach(*info);
        if (!reach.empty() && !has_tool(reach, m_selected_tool))
            m_selected_tool = reach.front();
    }
    RefreshFocusRail();
    post_event(SimpleEvent(EVT_AMS_SWITCH));
}

bool AMSControl::Enable(bool enable)
{
    for (auto item_it : m_ams_item_list) {
        if (item_it.second)
            item_it.second->Enable(enable);
    }

    m_button_extruder_feed->Enable(enable);
    m_button_extruder_back->Enable(enable);
    m_button_auto_refill->Enable(enable);
    m_button_ams_setting->Enable(enable);
    if (m_button_topology) m_button_topology->Enable(enable);
    return wxWindow::Enable(enable);
}

void AMSControl::SetAmsStep(std::string ams_id, std::string canid, AMSPassRoadType type, AMSPassRoadSTEP step, int tool)
{
    const auto apply_one = [this](const std::string& id, const std::string& slot, AMSPassRoadType road_type, AMSPassRoadSTEP road_step) {
        const std::string shown_slot = road_step == AMSPassRoadSTEP::AMS_ROAD_STEP_NONE ? std::string() : slot;
        for (auto& info : m_ams_info)
            if (info.ams_id == id) {
                info.current_step = road_step;
                info.current_can_id = shown_slot;
            }
        for (auto& info : m_ext_info)
            if (info.ams_id == id) {
                info.current_step = road_step;
                info.current_can_id = shown_slot;
            }
        if (AmsItem* item = find_item(id))
            item->SetAmsStep(id, shown_slot, road_type, road_step);
    };

    if (tool < 0) {
        apply_one(ams_id, canid, type, step);
        return;
    }

    std::string old_ams;
    const auto old_it = m_tool_roads.find(tool);
    if (old_it != m_tool_roads.end())
        old_ams = old_it->second.ams_id;
    if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_NONE)
        m_tool_roads.erase(tool);
    else
        m_tool_roads[tool] = ToolRoadState{ ams_id, canid, type, step };

    apply_one(ams_id, canid, type, step);
    if (old_ams.empty() || old_ams == ams_id)
        return;

    for (const auto& [other_tool, state] : m_tool_roads) {
        if (other_tool == tool || state.ams_id != old_ams)
            continue;
        apply_one(state.ams_id, state.can_id, state.type, state.step);
        return;
    }
    apply_one(old_ams, std::string(), AMSPassRoadType::AMS_ROAD_TYPE_UNLOAD, AMSPassRoadSTEP::AMS_ROAD_STEP_NONE);
}

void AMSControl::on_filament_load(wxCommandEvent &event)
{
    /*If the filament is unknown, show warning*/
    const auto& filament_id = get_filament_id(m_focus_unit_ams, GetCurrentCan(m_focus_unit_ams));
    if (filament_id.empty())
    {
        MessageDialog msg_dlg(nullptr, _L("Filament type is unknown which is required to perform this action. Please set target filament's informations."),
                              wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    for (auto i = 0; i < m_ams_info.size(); i++) {
        if (m_ams_info[i].ams_id == m_focus_unit_ams) { m_ams_info[i].current_action = AMSAction::AMS_ACTION_LOAD; }
    }
    post_event(SimpleEvent(EVT_AMS_LOAD));
}

void AMSControl::on_extrusion_cali(wxCommandEvent &event)
{
    for (auto i = 0; i < m_ams_info.size(); i++) {
        if (m_ams_info[i].ams_id == m_focus_unit_ams) { m_ams_info[i].current_action = AMSAction::AMS_ACTION_CALI; }
    }
    post_event(SimpleEvent(EVT_AMS_EXTRUSION_CALI));
}

void AMSControl::on_filament_unload(wxCommandEvent &event)
{
    for (auto i = 0; i < m_ams_info.size(); i++) {
        if (m_ams_info[i].ams_id == m_focus_unit_ams) { m_ams_info[i].current_action = AMSAction::AMS_ACTION_UNLOAD; }
    }
    post_event(SimpleEvent(EVT_AMS_UNLOAD));
}

void AMSControl::auto_refill(wxCommandEvent& event)
{
    post_event(SimpleEvent(EVT_AMS_FILAMENT_BACKUP));
}

void AMSControl::on_ams_setting_click(wxMouseEvent &event)
{
    post_event(SimpleEvent(EVT_AMS_SETTINGS));
}

void AMSControl::on_topology_click(wxCommandEvent &event)
{
    (void)event;
    DeviceManager* dev = wxGetApp().getDeviceManager();
    MachineObject* obj = dev ? dev->get_selected_machine() : nullptr;
    if (!obj)
        return;
    AMSTopologyDialog dlg(this, obj);
    if (dlg.ShowModal() == wxID_OK)
        SelectSlot(dlg.selected_ams_id(), dlg.selected_slot_id(), dlg.selected_tool());
}

std::tuple<bool, bool> AMSControl::isFilaSwitchReady()
{
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return {false, false};
    MachineObject* obj = dev->get_selected_machine();
    if (!obj) return {false, false};
    // Orca: GetFilaSwitch() is a raw non-null accessor (BBS returns a shared_ptr).
    DevFilaSwitch* fila_switch = obj->GetFilaSwitch();
    if (fila_switch)
    {
        return {fila_switch->IsInstalled(), fila_switch->IsReady()};
    }
    return {false, false};
}

void AMSControl::show_switcher_status(bool show)
{
    // Orca: never materialize the banner on printers that never request it, so the AMS control is
    // byte-identical without a Filament Track Switch (UpdateAms calls this with show=false every refresh).
    if (!show && tipPanel == nullptr) { return; }

    if (tipPanel == nullptr)
    {
        m_sizer_body->Add(0, 0, 1, wxEXPAND | wxTOP, FromDIP(5));
        tipPanel = new wxPanel(m_amswin);
        tipPanel->SetBackgroundColour(wxColour(255, 153, 0));
        tipSizer = new wxBoxSizer(wxHORIZONTAL);
        tipPanel->SetSizer(tipSizer);
        icon = new wxStaticBitmap(tipPanel, wxID_ANY,
            wxArtProvider::GetBitmap(wxART_INFORMATION, wxART_MESSAGE_BOX, wxSize(FromDIP(16), FromDIP(16))));
        tipSizer->Add(icon, 0, wxALL, FromDIP(8));
        tipText = new wxStaticText(tipPanel, wxID_ANY, _L("AMS has not been initialized. Please initialize it before use."));
        tipText->SetForegroundColour(wxColour(255, 255, 255));
        tipText->SetFont(wxFont(10, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_BOLD));
        tipText->Wrap(-1);
        tipText->SetMinSize(wxSize(-1, -1));
        tipSizer->Add(tipText, 0, wxALL | wxALIGN_CENTER_VERTICAL | wxEXPAND, FromDIP(8));
        m_sizer_body->Add(tipPanel, 1, wxEXPAND, 0);
    }
    if (tipPanel->IsShown() == show)
    {
        return;
    }
    tipPanel->Show(show);
    m_amswin->Layout();
    m_amswin->Fit();
}

void AMSControl::parse_object(MachineObject* obj) {
    if (!obj || obj->GetFilaSystem()->GetAmsList().size() == 0)
    {
        return;
    }
    m_ams_info.clear();
    for (auto ams : obj->GetFilaSystem()->GetAmsList())
    {
        AMSinfo info;
        info.parse_ams_info(obj, ams.second);
        m_ams_info.push_back(info);
    }
}

std::string AMSControl::get_filament_id(const std::string& ams_id, const std::string& can_id)
{
    for (const auto& ams_info : m_ams_info)
    {
        if (ams_info.ams_id == m_focus_unit_ams)
        {
            bool found = false;
            const auto& can_info = ams_info.get_caninfo(this->GetCurrentCan(m_focus_unit_ams), found);
            if (found)
            {
                return can_info.filament_id;
            }
        }
    }

    for (const auto& ext_info : m_ext_info)
    {
        if (ext_info.ams_id == m_focus_unit_ams)
        {
            bool found = false;
            const auto& can_info = ext_info.get_caninfo(this->GetCurrentCan(m_focus_unit_ams), found);
            if (found)
            {
                return can_info.filament_id;
            }
        }
    }

    return std::string();
}

void AMSControl::on_clibration_again_click(wxMouseEvent &event) { post_event(SimpleEvent(EVT_AMS_CLIBRATION_AGAIN)); }

void AMSControl::on_clibration_cancel_click(wxMouseEvent &event) { post_event(SimpleEvent(EVT_AMS_CLIBRATION_CANCEL)); }

void AMSControl::post_event(wxEvent &&event)
{
    event.SetEventObject(m_parent);
    wxPostEvent(m_parent, event);
}

}} // namespace Slic3r::GUI
