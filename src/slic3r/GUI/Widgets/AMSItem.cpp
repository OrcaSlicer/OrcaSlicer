#include "AMSItem.hpp"
#include "Label.hpp"
#include "../I18N.hpp"
#include "../format.hpp"
#include "../GUI_App.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "../FilamentBitmapUtils.hpp"
#include "../Utils/WxFontUtils.hpp"

#include "slic3r/GUI/DeviceTab/uiAmsHumidityPopup.h"

#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevConfig.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/Utils/NetworkAgent.hpp"

#include <set>
#include <wx/anybutton.h>
#include <wx/colour.h>
#include <wx/event.h>
#include <string>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include <wx/control.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <wx/peninfobase.h>
#include <cstdlib>
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include <vector>
#include "libslic3r/libslic3r.h"
#include <cmath>
#include <algorithm>
#include <wx/chartype.h>
#include <wx/wxcrt.h>
#include "slic3r/GUI/Widgets/Button.hpp"
#include <optional>
#include <utility>
#include <cstddef>
#include <wx/simplebook.h>
#include <wx/dcgraph.h>
#include <wx/graphics.h>
#include <memory>
#include <set>

#include <boost/log/trivial.hpp>
#include <wx/timer.h>
#include <wx/sizer.h>
#include <wx/scrolwin.h>

#include "CalibUtils.hpp"
#include "slic3r/GUI/wxExtensions.hpp"

namespace Slic3r::GUI { struct SimpleEvent; }



namespace Slic3r { namespace GUI {

    static const wxColour AMS_TRAY_DEFAULT_COL = wxColour(255, 255, 255);
    wxDEFINE_EVENT(EVT_AMS_LOAD, SimpleEvent);
    wxDEFINE_EVENT(EVT_AMS_UNLOAD, SimpleEvent);
    wxDEFINE_EVENT(EVT_AMS_SETTINGS, SimpleEvent);
    wxDEFINE_EVENT(EVT_AMS_FILAMENT_BACKUP, SimpleEvent);
    wxDEFINE_EVENT(EVT_AMS_REFRESH_RFID, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_ON_SELECTED, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_ON_FILAMENT_EDIT, wxCommandEvent);
    wxDEFINE_EVENT(EVT_VAMS_ON_FILAMENT_EDIT, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_CLIBRATION_AGAIN, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_CLIBRATION_CANCEL, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_GUIDE_WIKI, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_RETRY, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_SHOW_HUMIDITY_TIPS, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_UNSELETED_VAMS, wxCommandEvent);
    wxDEFINE_EVENT(EVT_AMS_SWITCH, SimpleEvent);


#define AMS_CANS_SIZE wxSize(FromDIP(284), -1)
//#define AMS_CANS_WINDOW_SIZE wxSize(FromDIP(264), 144)
//#define AMS_SINGLE_CAN_SIZE wxSize(FromDIP(78), 144)
#define AMS_CANS_WINDOW_SIZE wxSize(FromDIP(264), FromDIP(174))
#define AMS_SINGLE_CAN_SIZE wxSize(FromDIP(78), FromDIP(174))

int generic_ams_layout_width(wxWindow *window, int lane_count)
{
    const int base_width = window->FromDIP(264);
    const int lane_width = window->FromDIP(52);
    const int lane_gap = window->FromDIP(4);
    if (lane_count <= 4)
        return base_width;

    // Lane centers are distributed as width * (index + 1) / (count + 1).
    // Keep at least one card width plus the requested gap between centers.
    return std::max(base_width, (lane_count + 1) * (lane_width + lane_gap));
}

std::vector<int> generic_ams_lane_centers(int lane_count, int width)
{
    std::vector<int> centers;
    if (lane_count <= 0)
        return centers;

    centers.reserve(lane_count);
    for (int lane = 0; lane < lane_count; ++lane)
        centers.push_back(width * (lane + 1) / (lane_count + 1));
    return centers;
}

int generic_ams_preview_width(wxWindow *window, int lane_count)
{
    const int base_width = window->FromDIP(52);
    const int lane_width = window->FromDIP(9);
    const int lane_gap = window->FromDIP(4);
    if (lane_count <= 0)
        return base_width;

    return std::max(base_width, lane_count * lane_width + (lane_count + 1) * lane_gap);
}

bool use_generic_ams_layout(AMSModel model)
{
    return model == AMSModel::GENERIC_AMS;
}

#define AMS_RACK_CANS_WINDOW_SIZE wxSize(FromDIP(264), FromDIP(300))

// Rack AMS (ZMULTI) slot rows, top to bottom. Follows Bambu Studio's AMS_PREVIEW_SLOT_GRID
// ({1,3,5,7} over {0,2,4,6,8} for 9 slots) and generalises it to the reported slot count.
static std::vector<std::vector<int>> rack_ams_slot_rows(size_t slot_count)
{
    std::vector<int> top, bottom;
    for (int i = 0; i < (int)slot_count; ++i) { (i % 2 ? top : bottom).push_back(i); }
    return { top, bottom };
}

bool AMSinfo::parse_ams_info(MachineObject *obj, DevAms *ams, bool remain_flag, bool humidity_flag)
{
    if (!ams) return false;
    this->ams_id = ams->GetAmsId();

    if (ams->SupportHumidity()){
        this->ams_humidity = ams->GetHumidityLevel();
    }
    else{
        this->ams_humidity = -1;
    }

    this->humidity_raw = ams->GetHumidityPercent();
    this->left_dray_time = ams->GetLeftDryTime();
    this->current_temperature = ams->GetCurrentTemperature();
    this->ams_type = AMSModel(ams->GetAmsType());
    this->drying_supported = ams->SupportDrying();
    this->is_drying = ams->AmsIsDrying();

    nozzle_id = ams->GetExtruderId();
    switch_pos = ams->GetSwitcherPos(); // Orca: carry the switch inlet for inlet-aware panel placement

    // Orca: carry the topology reach and identity into the widget layer. OPCP units may have more
    // lanes than the configured trays they report, so lane_count comes from the manifest first.
    feeds.clear();
    routed_tool = ams->GetRoutedTool();
    display_name = std::string(wxString(ams->GetDisplayName()).ToUTF8());
    const auto bounded = ams->GetBindedExtruderSet();
    feeds.assign(bounded.begin(), bounded.end());
    // An OPCP unit with no manifest entry is bound to no extruder instead of the default 0.
    const bool unbound_opcp = obj && bounded.empty();
    int topology_lane_count = 0;
    if (obj) {
        int aid = -1;
        try { aid = std::stoi(ams_id); } catch (...) {}
        if (const DevTopologyUnit* unit = aid >= 0 && obj->GetFilaSystem() ? obj->GetFilaSystem()->GetTopologyUnit(aid) : nullptr)
            topology_lane_count = unit->lane_count;
    }
    if (topology_lane_count <= 0)
        topology_lane_count = ams->GetSlotCount();
    lane_count = std::max(1, topology_lane_count);
    lane_tools.assign(static_cast<size_t>(lane_count), {});
    for (int slot = 0; slot < lane_count; ++slot) {
        std::set<int> tools = ams->GetLaneTools(slot);
        if (tools.empty() && !feeds.empty())
            tools.insert(feeds.begin(), feeds.end());
        if (tools.empty() && !unbound_opcp && nozzle_id >= 0)
            tools.insert(nozzle_id);
        lane_tools[static_cast<size_t>(slot)].assign(tools.begin(), tools.end());
    }
    lane_nozzles.clear();
    const auto& stored_nozzles = ams->GetLaneNozzles();
    if (!stored_nozzles.empty()) {
        lane_nozzles.assign(static_cast<size_t>(lane_count), -1);
        for (int slot = 0; slot < lane_count && slot < static_cast<int>(stored_nozzles.size()); ++slot)
            lane_nozzles[static_cast<size_t>(slot)] = stored_nozzles[static_cast<size_t>(slot)];
    } else if (ams->IsRackAms() && ams->IsRackConnected() && obj && obj->GetNozzleSystem()) {
        int ams_id_int = -1;
        try { ams_id_int = std::stoi(ams_id); } catch (...) {}
        if (ams_id_int >= 0) {
            const std::vector<int> derived = obj->GetNozzleSystem()->GetRackLaneNozzles(ams_id_int, lane_count);
            if (!derived.empty())
                lane_nozzles = derived;
        }
    }
    if (is_rack_ams_model(ams_type)) {
        // Rack units report humidity, temperature and drying per zone; the compact card shows the drying zone's.
        const DevAms::DevAmsZone* zone = ams->FindDryZone();
        if (!zone)
            zone = ams->FindEnvZone();
        if (zone) {
            if (humidity_raw < 0 && zone->humidity_percent >= 0)
                humidity_raw = zone->humidity_percent;
            if (left_dray_time <= 0 && zone->left_dry_time > 0)
                left_dray_time = zone->left_dry_time;
            if (current_temperature == INVALID_AMS_TEMPERATURE && zone->current_temperature != INVALID_AMS_TEMPERATURE)
                current_temperature = zone->current_temperature;
        }
    }
    cans.clear();
    // A unit lists only its configured slots, which may be any of its lanes (OPCP 06, Trays):
    // draw those by id.
    std::vector<int> slot_ids;
    for (const auto& tray : ams->GetTrays()) {
        try {
            slot_ids.push_back(std::stoi(tray.first));
        } catch (...) {}
    }
    std::sort(slot_ids.begin(), slot_ids.end());
    for (const int i : slot_ids) {
        auto    it = ams->GetTrays().find(std::to_string(i));
        Caninfo info;
        // tray is exists
        if (it != ams->GetTrays().end() && it->second->is_exists) {
            info.is_empty = it->second->is_empty;
            if (it->second->is_tray_info_ready()) {
                info.can_id        = it->second->id;
                info.ctype         = it->second->ctype;
                info.material_name = it->second->get_display_filament_type();
                info.cali_idx      = it->second->cali_idx;
                info.filament_id   = it->second->setting_id;
                if (!it->second->color.empty()) {
                    info.material_colour = DevAmsTray::decode_color(it->second->color);
                } else {
                    // set to white by default
                    info.material_colour = AMS_TRAY_DEFAULT_COL;
                }

                for (std::string cols:it->second->cols) {
                    info.material_cols.push_back(DevAmsTray::decode_color(cols));
                }

                if (DevFilaSystem::IsBBL_Filament(it->second->tag_uid)) {
                    info.material_state = AMSCanType::AMS_CAN_TYPE_BRAND;
                } else {
                    info.material_state = AMSCanType::AMS_CAN_TYPE_THIRDBRAND;
                }

                info.material_remain = remain_flag && it->second->is_remain_known() ? it->second->remain : 100;


            } else {
                info.can_id = it->second->id;
                info.material_name = "";
                info.cali_idx      = -1;
                info.filament_id   = "";
                info.ctype = 0;
                info.material_colour = AMS_TRAY_DEFAULT_COL;
                info.material_state = AMSCanType::AMS_CAN_TYPE_THIRDBRAND;
            }

            if (it->second->is_tray_info_ready() && obj->cali_version >= 0) {
                CalibUtils::get_pa_k_n_value_by_cali_idx(obj, it->second->cali_idx, info.k, info.n);
            }
            else {
                info.k = it->second->k;
                info.n = it->second->n;
            }
        } else {
            //info.can_id = i;
            info.can_id         = std::to_string(i);
            info.material_state = AMSCanType::AMS_CAN_TYPE_EMPTY;
        }
        if (i >= 0 && i < static_cast<int>(lane_tools.size()))
            info.tool_ids = lane_tools[static_cast<size_t>(i)];
        info.can_refresh = !obj->get_agent() || obj->get_agent()->supports_ams_slot_refresh();
        cans.push_back(info);
    }
    return true;
}

int external_holder_tool(const MachineObject* obj, int holder_ams_id)
{
    if (holder_ams_id < 0 || holder_ams_id > VIRTUAL_TRAY_MAIN_ID)
        return -1;
    const int candidate = VIRTUAL_TRAY_MAIN_ID - holder_ams_id;
    const DevExtderSystem* ext_sys = obj ? obj->GetExtderSystem() : nullptr;
    if (!ext_sys)
        return -1;
    std::vector<int> tools;
    for (const DevExtder& ext : ext_sys->GetExtruders())
        tools.push_back(ext.GetExtId());
    if (std::find(tools.begin(), tools.end(), candidate) != tools.end())
        return candidate;
    if (tools.size() == 1)
        return tools.front();
    return -1;
}

void AMSinfo::parse_ext_info(MachineObject* obj, DevAmsTray tray) {

    this->ams_id = tray.id;
    this->ams_type = AMSModel::EXT_AMS;
    Caninfo info;
    info.can_id = std::to_string(0);
    info.is_empty = tray.is_empty;
    this->cans.clear();

    int virtual_tray_id = -1;
    try {
        std::size_t parsed = 0;
        const int id = std::stoi(tray.id, &parsed);
        if (parsed == tray.id.size() && id >= 0 && id <= VIRTUAL_TRAY_MAIN_ID)
            virtual_tray_id = id;
    } catch (...) {}
    this->nozzle_id = external_holder_tool(obj, virtual_tray_id);
    lane_count = 1;
    const std::vector<int> target = this->nozzle_id >= 0 ? std::vector<int>{this->nozzle_id} : std::vector<int>{};
    lane_tools.assign(1, target);
    lane_nozzles.clear();
    drying_supported = false;
    feeds = target;

    if (tray.is_tray_info_ready()) {
        info.ctype = tray.ctype;
        info.material_name = tray.get_display_filament_type();
        info.cali_idx    = tray.cali_idx;
        info.filament_id = tray.setting_id;
        if (!tray.color.empty()) {
            info.material_colour = DevAmsTray::decode_color(tray.color);
        }
        else {
            // set to white by default
            info.material_colour = AMS_TRAY_DEFAULT_COL;
        }

        for (std::string cols : tray.cols) {
            info.material_cols.push_back(DevAmsTray::decode_color(cols));
        }
        info.material_remain = 100;
    }
    else {
        info.material_name = "";
        info.cali_idx    = -1;
        info.filament_id = "";
        info.ctype = 0;
        info.material_colour = AMS_TRAY_DEFAULT_COL;
    }
    info.material_state = AMSCanType::AMS_CAN_TYPE_VIRTUAL;
    if (tray.is_tray_info_ready() && obj->cali_version >= 0) {
        CalibUtils::get_pa_k_n_value_by_cali_idx(obj, tray.cali_idx, info.k, info.n);
    }
    else {
        info.k = tray.k;
        info.n = tray.n;
    }
    if (this->nozzle_id >= 0)
        info.tool_ids = {this->nozzle_id};
    this->cans.push_back(info);
}

int AMSinfo::can_position(const std::string& can_id) const
{
    for (std::size_t position = 0; position < cans.size(); ++position)
        if (cans[position].can_id == can_id)
            return static_cast<int>(position);
    return -1;
}

std::string AMSinfo::can_id_at(int position) const
{
    return position >= 0 && static_cast<std::size_t>(position) < cans.size() ? cans[static_cast<std::size_t>(position)].can_id
                                                                               : std::string();
}

bool AMSinfo::same_slots(const AMSinfo& other) const
{
    return std::equal(cans.begin(), cans.end(), other.cans.begin(), other.cans.end(),
                      [](const Caninfo& a, const Caninfo& b) { return a.can_id == b.can_id; });
}

Caninfo AMSinfo::get_caninfo(const std::string& can_id, bool& found) const
{
    const int position = can_position(can_id);
    found              = position >= 0;
    return found ? cans[static_cast<std::size_t>(position)] : Caninfo();
};

int AMSinfo::get_humidity_display_idx() const
{
    if (ams_type == AMSModel::GENERIC_AMS)
    {
        if (ams_humidity > 0 && ams_humidity < 6)
        {
            return ams_humidity;
        }

        // A printer with no humidity reading sends -1, which draws no badge
        if (ams_humidity < 0)
        {
            return -1;
        }
    }
    else if (ams_type == AMSModel::N3F_AMS || ams_type == AMSModel::N3S_AMS || is_rack_ams_model(ams_type))
    {
        if (humidity_raw < 20)
        {
            return 5;
        }
        else if (humidity_raw < 40)
        {
            return 4;
        }
        else if (humidity_raw < 60)
        {
            return 3;
        }
        else if (humidity_raw < 80)
        {
            return 2;
        }
        else
        {
            return 1;
        }
    }

    //assert(false && "Invalid AMS type for humidity display");
    return 1;
}

// Orca: inlet-aware panel routing. REF placed AMS by switch inlet (POS_IN_A/B) via a tray-level binding
// that Orca's pull-mode fila model does not carry; the AMS-level DevAms::GetSwitcherPos() does, and it is
// stashed in switch_pos. When a Filament Track Switch is installed the device pins nozzle_id to MAIN for
// command consumers, so placement follows the inlet here instead (POS_IN_B -> main/right, POS_IN_A ->
// deputy/left). switch_pos is empty on switch-less machines and for ext spools (no tray-level inlet in the
// kept model), so this reduces to the original nozzle_id == MAIN_EXTRUDER_ID test — identical behavior.
bool AMSinfo::routes_to_main_extruder() const
{
    if (switch_pos.has_value())
        return switch_pos.value() == DevFilaSwitch::SwitchPos::POS_IN_B;
    return nozzle_id == MAIN_EXTRUDER_ID;
}

std::vector<int> AMSinfo::can_tools(const Caninfo& can) const
{
    if (!can.tool_ids.empty())
        return can.tool_ids;
    try {
        const int slot = std::stoi(can.can_id);
        if (slot >= 0 && slot < static_cast<int>(lane_tools.size()) && !lane_tools[static_cast<size_t>(slot)].empty())
            return lane_tools[static_cast<size_t>(slot)];
    } catch (...) {}
    if (!feeds.empty())
        return feeds;
    if (nozzle_id >= 0)
        return {nozzle_id};
    return {};
}

bool AMSinfo::is_shared() const
{
    std::set<int> all;
    for (const auto& tools : lane_tools)
        all.insert(tools.begin(), tools.end());
    all.insert(feeds.begin(), feeds.end());
    for (const Caninfo& can : cans)
        all.insert(can.tool_ids.begin(), can.tool_ids.end());
    if (all.empty())
        return false;
    return all.size() > 1;
}

/*************************************************
Description:AMSExtText
**************************************************/

AMSExtText::AMSExtText(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size)
{
    wxWindow::Create(parent, id, pos, AMS_REFRESH_SIZE);
    SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));

    Bind(wxEVT_PAINT, &AMSExtText::paintEvent, this);
    SetSize(AMS_REFRESH_SIZE);
    SetMinSize(AMS_REFRESH_SIZE);
}

AMSExtText::~AMSExtText() {}

void AMSExtText::msw_rescale()
{
    Layout();
    Fit();
    Refresh();
}

void AMSExtText::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSExtText::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSExtText::doRender(wxDC& dc)
{
    auto size = GetSize();

    dc.SetPen(wxPen(StateColor::darkModeColorFor(AMS_CONTROL_GRAY800), 2, wxPENSTYLE_SOLID));
    dc.SetTextForeground(StateColor::darkModeColorFor(AMS_CONTROL_GRAY800));
    dc.SetFont(Label::Body_13);
    WxFontUtils::get_suitable_font_size(0.7 * size.GetHeight(), dc);

    auto    tsize = dc.GetMultiLineTextExtent(_L("Ext"));
    wxPoint pot(FromDIP((size.x - tsize.x) / 2), FromDIP((size.y - tsize.y) / 2));
    dc.DrawText(_L("Ext"), pot);
}


/*************************************************
Description:AMSrefresh
**************************************************/

AMSrefresh::AMSrefresh() { SetFont(Label::Body_10);}

AMSrefresh::AMSrefresh(wxWindow *parent, std::string ams_id, wxString can_id, Caninfo info, const wxPoint &pos, const wxSize &size) : AMSrefresh()
{
    m_can_id = can_id.ToStdString();
    create(parent, wxID_ANY, pos, size);

    UpdateInfo(ams_id, info);
}

AMSrefresh::AMSrefresh(wxWindow *parent, std::string ams_id, int can_id, Caninfo info, const wxPoint &pos, const wxSize &size) : AMSrefresh()
{
    m_can_id = wxString::Format("%d", can_id).ToStdString();
    create(parent, wxID_ANY, pos, size);

    UpdateInfo(ams_id, info);
}

 AMSrefresh::~AMSrefresh()
 {
     if (m_playing_timer) {
         m_playing_timer->Stop();
         delete m_playing_timer;
         m_playing_timer = nullptr;
     }
 }

void AMSrefresh::create(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size)
{
    wxWindow::Create(parent, id, pos, size, wxBORDER_NONE);
    SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));

    Bind(wxEVT_TIMER, &AMSrefresh::on_timer, this);
    Bind(wxEVT_PAINT, &AMSrefresh::paintEvent, this);
    Bind(wxEVT_ENTER_WINDOW, &AMSrefresh::OnEnterWindow, this);
    Bind(wxEVT_LEAVE_WINDOW, &AMSrefresh::OnLeaveWindow, this);
    Bind(wxEVT_LEFT_DOWN, &AMSrefresh::OnClick, this);

    m_bitmap_normal   = ScalableBitmap(this, "ams_refresh_normal", 32);
    m_bitmap_selected = ScalableBitmap(this, "ams_refresh_selected", 32);

    m_bitmap_ams_rfid_0 = ScalableBitmap(this, "ams_rfid_0", 32);
    m_bitmap_ams_rfid_1 = ScalableBitmap(this, "ams_rfid_1", 32);
    m_bitmap_ams_rfid_2 = ScalableBitmap(this, "ams_rfid_2", 32);
    m_bitmap_ams_rfid_3 = ScalableBitmap(this, "ams_rfid_3", 32);
    m_bitmap_ams_rfid_4 = ScalableBitmap(this, "ams_rfid_4", 32);
    m_bitmap_ams_rfid_5 = ScalableBitmap(this, "ams_rfid_5", 32);
    m_bitmap_ams_rfid_6 = ScalableBitmap(this, "ams_rfid_6", 32);
    m_bitmap_ams_rfid_7 = ScalableBitmap(this, "ams_rfid_7", 32);

    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_0);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_1);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_2);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_3);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_4);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_5);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_6);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_7);

    m_playing_timer = new wxTimer();
    m_playing_timer->SetOwner(this);

    SetSize(AMS_REFRESH_SIZE);
    SetMinSize(AMS_REFRESH_SIZE);
    SetMaxSize(AMS_REFRESH_SIZE);
    Refresh();
}

void AMSrefresh::on_timer(wxTimerEvent &event)
{
    //if (m_rotation_angle >= m_rfid_bitmap_list.size()) {
    //    m_rotation_angle = 0;
    //} else {
    //    m_rotation_angle++;
    //}
    Refresh();
}

void AMSrefresh::PlayLoading()
{
    if (m_play_loading || !m_info.can_refresh)  return;

    m_play_loading = true;
    m_playing_timer->Start(AMS_REFRESH_PLAY_LOADING_TIMER);
    Refresh();
}

void AMSrefresh::StopLoading()
{
    if (!m_play_loading) return;

    m_playing_timer->Stop();
    m_play_loading = false;
    Refresh();
}

void AMSrefresh::OnEnterWindow(wxMouseEvent &evt)
{
    m_selected = true;
    Refresh();
}

void AMSrefresh::OnLeaveWindow(wxMouseEvent &evt)
{
    m_selected = false;
    Refresh();
}

void AMSrefresh::OnClick(wxMouseEvent &evt) {
    post_event(wxCommandEvent(EVT_AMS_REFRESH_RFID));
}

void AMSrefresh::post_event(wxCommandEvent &&event)
{
    if (m_play_loading) { return;}

    if (!m_info.can_refresh)
        return;
    event.SetString(m_info.can_id);
    event.SetInt(atoi(m_ams_id.c_str()));
    event.SetEventObject(m_parent);
    wxPostEvent(m_parent, event);
    event.Skip();
}

void AMSrefresh::paintEvent(wxPaintEvent &evt)
{
    wxSize    size = GetSize();
    wxPaintDC dc(this);

    auto colour = StateColor::darkModeColorFor(wxColour("#363636")); // ORCA
    if (!wxWindow::IsEnabled()) { colour = StateColor::darkModeColorFor(AMS_CONTROL_GRAY500); }

    auto pot = wxPoint((size.x - m_bitmap_selected.GetBmpSize().x) / 2, (size.y - m_bitmap_selected.GetBmpSize().y) / 2);

    if (m_info.can_refresh) {
        if (!m_play_loading) {
            dc.DrawBitmap(m_selected ? m_bitmap_selected.bmp() : m_bitmap_normal.bmp(), pot);
        }
        else {
            /* m_bitmap_rotation    = ScalableBitmap(this, "ams_refresh_normal", 30);
             auto           image = m_bitmap_rotation.bmp().ConvertToImage();
             wxPoint        offset;
             auto           loading_img = image.Rotate(m_rotation_angle, wxPoint(image.GetWidth() / 2, image.GetHeight() / 2), true, &offset);
             ScalableBitmap loading_bitmap;
             loading_bitmap.bmp() = wxBitmap(loading_img);
             dc.DrawBitmap(loading_bitmap.bmp(), offset.x , offset.y);*/
            m_rotation_angle++;
            if (m_rotation_angle >= m_rfid_bitmap_list.size()) {
                m_rotation_angle = 0;
            }
            if (m_rfid_bitmap_list.size() <= 0)return;
            dc.DrawBitmap(m_rfid_bitmap_list[m_rotation_angle].bmp(), pot);
        }
    }

    dc.SetFont(Label::Body_10);
    //dc.SetTextForeground(StateColor::darkModeColorFor(AMS_CONTROL_BLACK_COLOUR));
    dc.SetTextForeground(colour);
    auto tsize = dc.GetTextExtent(m_refresh_id);
    pot        = wxPoint((size.x - tsize.x) / 2, (size.y - tsize.y) / 2);
    dc.DrawText(m_refresh_id, pot);
}

void AMSrefresh::UpdateInfo(std::string ams_id, Caninfo info)
{
    // A unit offers its tag re-read only when it reads spool tags and the printer takes the
    // command (OPCP 06, print.ams_get_rfid); without it the slot keeps its name and loses the button.
    // The manifest can change while the slot does not, so this is checked on every update.
    DeviceManager* devices      = wxGetApp().getDeviceManager();
    MachineObject* printer      = devices ? devices->get_selected_machine() : nullptr;
    const bool     disable_mode = printer && !printer->opcp_unit_reads_tags(atoi(ams_id.c_str()));
    if (disable_mode != m_disable_mode) {
        m_disable_mode = disable_mode;
        Refresh();
    }

    if (m_ams_id == ams_id && m_info == info)
    {
        return;
    }

    m_ams_id = ams_id;
    m_info   = info;

    if (!m_ams_id.empty() && !m_can_id.empty()) {
        DeviceManager* dev = wxGetApp().getDeviceManager();
        MachineObject* obj = dev ? dev->get_selected_machine() : nullptr;
        const DevAms*  ams = obj ? obj->GetFilaSystem()->GetAmsById(m_ams_id) : nullptr;
        auto aid = atoi(m_ams_id.c_str());
        auto tid = atoi(m_can_id.c_str());
        // A unit may have more than 4 lanes, so its slots are named by the unit's position,
        // as the sidebar and the mapping popup name them.
        const wxString position_label = printer ? printer->GetFilaSystem()->GetSlotLabelByPosition(aid, tid) : wxString();
        if (!position_label.empty()) {
            m_refresh_id = position_label;
        } else {
            // A rack AMS has tray ids of its own.
            auto tray_id = ams && ams->IsRackAms() ? ams->GetTrayId(tid) : aid * 4 + tid;
            m_refresh_id = wxGetApp().transition_tridid(tray_id, obj);
        }
    }

    Refresh();
}

void AMSrefresh::msw_rescale() {
    m_bitmap_normal     = ScalableBitmap(this, "ams_refresh_normal", 32);
    m_bitmap_selected   = ScalableBitmap(this, "ams_refresh_selected", 32);
    m_bitmap_ams_rfid_0 = ScalableBitmap(this, "ams_rfid_0", 32);
    m_bitmap_ams_rfid_1 = ScalableBitmap(this, "ams_rfid_1", 32);
    m_bitmap_ams_rfid_2 = ScalableBitmap(this, "ams_rfid_2", 32);
    m_bitmap_ams_rfid_3 = ScalableBitmap(this, "ams_rfid_3", 32);
    m_bitmap_ams_rfid_4 = ScalableBitmap(this, "ams_rfid_4", 32);
    m_bitmap_ams_rfid_5 = ScalableBitmap(this, "ams_rfid_5", 32);
    m_bitmap_ams_rfid_6 = ScalableBitmap(this, "ams_rfid_6", 32);
    m_bitmap_ams_rfid_7 = ScalableBitmap(this, "ams_rfid_7", 32);

    m_rfid_bitmap_list.clear();
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_0);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_1);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_2);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_3);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_4);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_5);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_6);
    m_rfid_bitmap_list.push_back(m_bitmap_ams_rfid_7);

    Layout();
    Refresh();
}

void AMSrefresh::DoSetSize(int x, int y, int width, int height, int sizeFlags)
{
    wxWindow::DoSetSize(x, y, width, height, sizeFlags);
}

/*************************************************
Description:AMSExtImage upon ext lib
**************************************************/

AMSExtImage::AMSExtImage(wxWindow* parent, AMSPanelPos ext_pos, int total_ext_num, bool over_ext, wxWindowID id, const wxPoint& pos)
{
    if (over_ext)
    {
        wxWindow::Create(parent, id, pos);
        SetMinSize(AMS_HUMIDITY_SIZE);
        SetMaxSize(AMS_HUMIDITY_SIZE);
        m_show_ams_ext = true;
    }
    else
    {
        wxWindow::Create(parent, id, pos);
        SetMinSize(wxSize(FromDIP(98), FromDIP(99)));
        SetMaxSize(wxSize(FromDIP(98), FromDIP(99)));

        m_show_ext = true;
    }

    m_ext_num = total_ext_num;
    m_ext_pos = ext_pos;
    SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));

    Bind(wxEVT_PAINT, &AMSExtImage::paintEvent, this);
}

AMSExtImage::~AMSExtImage() {}

const wxBitmap &AMSExtImage::get_bmp(const std::string &printer_type, bool is_ams_ext, AMSPanelPos pos)
{
    int pos_id = 0;
    if (pos == AMSPanelPos::LEFT_PANEL) { pos_id = 1;}
    std::string image_name = DevPrinterConfigUtil::get_printer_ext_img(printer_type, pos_id);
    if (image_name.empty())
        image_name = "external_spool_badge";

    int image_size = is_ams_ext ? 30 : 98;
    if ((m_ext_image.name() != image_name) || (m_ext_image.GetBmpWidth() != image_size)) {
        m_ext_image = ScalableBitmap(this, image_name, image_size);
    }

    return m_ext_image.bmp();
}

void AMSExtImage::msw_rescale()
{
    if (m_ext_image.bmp().IsOk()) {
        m_ext_image.msw_rescale();
    }

    Layout();
    Fit();
    Refresh();
}

void AMSExtImage::setShowAmsExt(bool show)
{
    if (m_show_ams_ext != show)
    {
        m_show_ams_ext = show;
        Refresh();
    }
}

void AMSExtImage::setTotalExtNum(const std::string &series_name, const std::string &printer_type, int num)
{
    if ((m_ext_num != num) || (m_series_name != series_name) || (m_printer_type_name != printer_type))
    {
        m_ext_num = num;
        m_series_name = series_name;
        m_printer_type_name = printer_type;
        Refresh();
    }
}

void AMSExtImage::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSExtImage::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSExtImage::doRender(wxDC& dc)
{
    auto size = GetSize();
    dc.SetPen(*wxTRANSPARENT_PEN);

    if (m_show_ams_ext)
    {
        const wxBitmap &bmp = get_bmp(m_printer_type_name, true, m_ext_pos);
        const wxSize bmp_size = ScalableBitmap::GetBmpSize(bmp);
        dc.DrawBitmap(bmp, wxPoint((size.x - bmp_size.x) / 2, (size.y - bmp_size.y) / 2));

        Layout();
        return;
    }

    if (m_show_ext)
    {
        const wxBitmap &bmp    = get_bmp(m_printer_type_name, false, m_ext_pos);
        const wxSize& bmp_size = ScalableBitmap::GetBmpSize(bmp);
        dc.DrawBitmap(bmp, wxPoint((size.x - bmp_size.x) / 2, (size.y - bmp_size.GetHeight())));

        Layout();
        return;
    }
}


// Orca: SwitcherImage — routing glyph drawn when a Filament Track Switch is installed.
void SwitcherImage::paintEvent(wxPaintEvent &evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void SwitcherImage::render(wxDC &dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({0, 0}, size, &dc, {0, 0});

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void SwitcherImage::doRender(wxDC &dc)
{
    auto size = GetSize();
    if (m_show_state){
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(*wxWHITE);
        dc.DrawBitmap(m_switcher.bmp(), wxPoint((size.x - m_switcher.GetBmpSize().x) / 2, 0));
    }
    Layout();
}

SwitcherImage::SwitcherImage(wxWindow *parent, wxWindowID id, std::string file_name, const wxSize& size, const wxPoint &pos)
{
    wxWindow::Create(parent, id, pos, size);
    SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));
    m_show_state = true;
    m_switcher = ScalableBitmap(this, file_name, 16);
    m_file_name = file_name;
    SetSize(size);
    SetMinSize(size);
    SetMaxSize(size);


    Bind(wxEVT_PAINT, &SwitcherImage::paintEvent, this);
}

SwitcherImage::~SwitcherImage() {}


/*************************************************
Description:AMSLib
**************************************************/
AMSLib::AMSLib(wxWindow *parent, std::string ams_idx, Caninfo info, AMSModelOriginType ext_type)
{
    m_border_color   = (wxColour(130, 130, 128));
    m_road_def_color = AMS_CONTROL_GRAY500;
    m_ext_type = ext_type;
    wxWindow::SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));
    create(parent);

    Bind(wxEVT_PAINT, &AMSLib::paintEvent, this);
    Bind(wxEVT_ENTER_WINDOW, &AMSLib::on_enter_window, this);
    Bind(wxEVT_LEAVE_WINDOW, &AMSLib::on_leave_window, this);
    Bind(wxEVT_LEFT_DOWN, &AMSLib::on_left_down, this);

    UpdateInfo(info, ams_idx, false);
}

AMSLib::~AMSLib()
{
}

void AMSLib::create(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size)
{
    wxWindow::Create(parent, id, pos, size);

    SetSize(AMS_CAN_LIB_SIZE);
    SetMinSize(AMS_CAN_LIB_SIZE);
    SetMaxSize(AMS_CAN_LIB_SIZE);
    auto m_sizer_body = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer *m_sizer_edit = new wxBoxSizer(wxHORIZONTAL);

    m_bitmap_editable       = ScalableBitmap(this, "ams_editable", 14);
    m_bitmap_editable_light = ScalableBitmap(this, "ams_editable_light", 14);
    m_bitmap_readonly       = ScalableBitmap(this, "ams_readonly", 14);
    m_bitmap_readonly_light = ScalableBitmap(this, "ams_readonly_light", 14);

    m_bitmap_extra_tray_left    = ScalableBitmap(this, "extra_ams_tray_left", 72);
    m_bitmap_extra_tray_right    = ScalableBitmap(this, "extra_ams_tray_right", 72);
    m_bitmap_extra_tray_mid = ScalableBitmap(this, "extra_ams_tray_mid", 72);

    m_bitmap_extra_tray_left_hover = ScalableBitmap(this, "extra_ams_tray_left_hover", 72);
    m_bitmap_extra_tray_right_hover = ScalableBitmap(this, "extra_ams_tray_right_hover", 72);
    m_bitmap_extra_tray_mid_hover = ScalableBitmap(this, "extra_ams_tray_mid_hover", 72);

    m_bitmap_extra_tray_left_selected = ScalableBitmap(this, "extra_ams_tray_left_selected", 72);
    m_bitmap_extra_tray_right_selected = ScalableBitmap(this, "extra_ams_tray_right_selected", 72);
    m_bitmap_extra_tray_mid_selected = ScalableBitmap(this, "extra_ams_tray_mid_selected", 72);


    m_sizer_body->Add(0, 0, 1, wxEXPAND, 0);
    m_sizer_body->Add(m_sizer_edit, 0, wxALIGN_CENTER, 0);
    m_sizer_body->Add(0, 0, 0, wxBOTTOM, GetSize().y * 0.12);
    SetSizer(m_sizer_body);
    Layout();
}

void AMSLib::on_enter_window(wxMouseEvent &evt)
{
    m_hover = true;
    Refresh();
}

void AMSLib::on_leave_window(wxMouseEvent &evt)
{
    m_hover = false;
    Refresh();
}

void AMSLib::on_left_down(wxMouseEvent &evt)
{
    if (!wxWindow::IsEnabled())
        return;
    if (m_info.material_state != AMSCanType::AMS_CAN_TYPE_EMPTY && m_info.material_state != AMSCanType::AMS_CAN_TYPE_NONE) {
        auto size = GetSize();
        auto pos  = evt.GetPosition();
        if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND || m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND ||
            m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL) {

            auto left = FromDIP(10);
            auto right = size.x - FromDIP(10);
            auto top = 0;
            auto bottom = 0;

            if (m_ams_model == AMSModel::GENERIC_AMS || m_ams_model == AMSModel::N3F_AMS || m_ams_model == AMSModel::N3S_AMS || m_ams_model == AMSModel::EXT_AMS) {
                top = (size.y - FromDIP(15) - m_bitmap_editable_light.GetBmpSize().y);
                bottom = size.y - FromDIP(15);
            }
            else if (m_ams_model == AMSModel::AMS_LITE) {
                top = (size.y - FromDIP(20) - m_bitmap_editable_light.GetBmpSize().y);
                bottom = size.y - FromDIP(20);
            }

            if (pos.x >= left && pos.x <= right && pos.y >= top && top <= bottom) {
                if (m_selected) {
                    if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL) {
                        post_event(wxCommandEvent(EVT_VAMS_ON_FILAMENT_EDIT));
                    }
                    else {
                        post_event(wxCommandEvent(EVT_AMS_ON_FILAMENT_EDIT));
                    }
                } else {
                    BOOST_LOG_TRIVIAL(trace) << "current amslib is not selected";
                }
            }
        }
    }
}


void AMSLib::paintEvent(wxPaintEvent &evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSLib::render(wxDC &dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y, 24);
    memdc.SelectObject(bmp);
    memdc.Blit({0, 0}, size, &dc, {0, 0});

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif

    // text
    if (m_ams_model == AMSModel::AMS_LITE || (m_ams_model == AMSModel::EXT_AMS && m_ext_type == AMSModelOriginType::LITE_EXT)) {
        render_lite_text(dc);
    }
    else{
        render_generic_text(dc);
    }
}

void AMSLib::render_lite_text(wxDC& dc)
{
    auto tmp_lib_colour = m_info.material_colour;

    change_the_opacity(tmp_lib_colour);
    auto temp_text_colour = AMS_CONTROL_GRAY800;

    if (tmp_lib_colour.GetLuminance() < 0.6) {
        temp_text_colour = AMS_CONTROL_WHITE_COLOUR;
    }
    else {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    if (m_info.material_remain < 50) {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    if (tmp_lib_colour.Alpha() == 0) {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    dc.SetFont(::Label::Body_13);
    dc.SetTextForeground(temp_text_colour);

    auto libsize = GetSize();
    if (!m_info.is_empty && (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND
        || m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND
        || m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL)) {

        if (m_info.material_name.empty()) {
            auto tsize = dc.GetMultiLineTextExtent("?");
            auto pot = wxPoint(0, 0);
            pot = wxPoint((libsize.x - tsize.x) / 2 + FromDIP(2), (libsize.y - tsize.y) / 2 - FromDIP(5));
            dc.DrawText(L("?"), pot);
        }
        else {
            auto tsize = dc.GetMultiLineTextExtent(m_info.material_name);
            std::vector<std::string> split_char_arr = { " ", "-" };
            bool has_split = false;
            std::string has_split_char = " ";

            for (std::string split_char : split_char_arr) {
                if (m_info.material_name.find(split_char) != std::string::npos) {
                    has_split = true;
                    has_split_char = split_char;
                }
            }

            if (has_split) {
                dc.SetFont(::Label::Body_10);
                auto line_top = m_info.material_name.substr(0, m_info.material_name.find(has_split_char));
                auto line_bottom = m_info.material_name.substr(m_info.material_name.find(has_split_char));

                auto line_top_tsize = dc.GetMultiLineTextExtent(line_top);
                auto line_bottom_tsize = dc.GetMultiLineTextExtent(line_bottom);

                auto pot_top = wxPoint((libsize.x - line_top_tsize.x) / 2 + FromDIP(3), (libsize.y - line_top_tsize.y) / 2 - line_top_tsize.y);
                dc.DrawText(line_top, pot_top);

                auto pot_bottom = wxPoint((libsize.x - line_bottom_tsize.x) / 2 + FromDIP(3), (libsize.y - line_bottom_tsize.y) / 2);
                dc.DrawText(line_bottom, pot_bottom);


            }
            else {
                dc.SetFont(::Label::Body_10);
                auto pot = wxPoint(0, 0);
                if (m_obj ) {
                    pot = wxPoint((libsize.x - tsize.x) / 2 + FromDIP(6), (libsize.y - tsize.y) / 2 - FromDIP(5));
                }
                dc.DrawText(m_info.material_name, pot);
            }
        }
    }

    if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY || m_info.is_empty) {
        auto tsize = dc.GetMultiLineTextExtent(_L("/"));
        auto pot = wxPoint((libsize.x - tsize.x) / 2 + FromDIP(2), (libsize.y - tsize.y) / 2 + FromDIP(3));
        dc.DrawText("/", pot);
    }
    render_reach_tag(dc, libsize);
}

void AMSLib::render_reach_tag(wxDC& dc, const wxSize& libsize)
{
    if (m_reach_tag.empty())
        return;
    dc.SetFont(Label::Body_9);
    const wxString tag = wxString::FromUTF8(m_reach_tag);
    const wxSize tsize = dc.GetTextExtent(tag);
    const int tag_w = tsize.x + FromDIP(4);
    const int tag_h = tsize.y + FromDIP(2);
    dc.SetPen(wxPen(StateColor::darkModeColorFor(AMS_CONTROL_DISABLE_COLOUR), 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR)));
    dc.DrawRoundedRectangle(libsize.x - tag_w - FromDIP(2), FromDIP(2), tag_w, tag_h, FromDIP(2));
    dc.SetTextForeground(StateColor::darkModeColorFor(AMS_CONTROL_GRAY700));
    dc.DrawText(tag, libsize.x - tag_w, FromDIP(2));
}

void AMSLib::render_generic_text(wxDC &dc)
{
    // K/N comes from the printer's pressure-advance table; a printer that keeps none shows no value.
    const bool k_supported = !m_obj || m_obj->selects_pa_entry();
    const bool show_kn = m_show_kn && k_supported;
    bool show_k_value = k_supported;
    if (!k_supported || m_info.material_name.empty()) {
        show_k_value = false;
    }
    else if (m_info.cali_idx == -1 || (m_obj && (CalibUtils::get_selected_calib_idx(m_obj->pa_calib_tab, m_info.cali_idx) == -1))) {
        if (m_obj && m_obj->GetConfig()->SupportCalibrationPA_FlowAuto())
            show_k_value = false;
        else
            get_default_k_n_value(m_info.filament_id, m_info.k, m_info.n);
    }
    else if (abs(m_info.k) < EPSILON) {
        show_k_value = false;
    }

    auto tmp_lib_colour = m_info.material_colour;
    change_the_opacity(tmp_lib_colour);

    auto temp_text_colour = AMS_CONTROL_GRAY800;

    if (tmp_lib_colour.GetLuminance() < 0.6) {
        temp_text_colour = AMS_CONTROL_WHITE_COLOUR;
    }
    else {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    if (m_info.material_remain < 50) {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    if (tmp_lib_colour.Alpha() == 0) {
        temp_text_colour = AMS_CONTROL_GRAY800;
    }

    dc.SetFont(::Label::Body_13);
    dc.SetTextForeground(temp_text_colour);
    auto alpha = m_info.material_colour.Alpha();
    if (alpha != 0 && alpha != 255 && alpha != 254) {
        dc.SetTextForeground(*wxBLACK);
    }

    auto libsize = GetSize();
    if (!m_info.is_empty && (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND
        || m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND
        || m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL)) {

        if (m_info.material_name.empty() /*&&  m_info.material_state != AMSCanType::AMS_CAN_TYPE_VIRTUAL*/) {
            auto tsize = dc.GetMultiLineTextExtent("?");
            auto pot = wxPoint(0, 0);

            if (m_obj && show_k_value) {
                pot = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 - FromDIP(9));
            }
            else {
                pot = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 + FromDIP(3));
            }
            dc.DrawText(L("?"), pot);

        }
        else {
            auto tsize = dc.GetMultiLineTextExtent(m_info.material_name);
            std::vector<std::string> split_char_arr = { " ", "-" };
            bool has_split = false;
            std::string has_split_char = " ";

            for (std::string split_char : split_char_arr) {
                if (m_info.material_name.find(split_char) != std::string::npos) {
                    has_split = true;
                    has_split_char = split_char;
                }
            }


            if (has_split) {
                dc.SetFont(::Label::Body_12);

                auto line_top = m_info.material_name.substr(0, m_info.material_name.find(has_split_char));
                auto line_bottom = m_info.material_name.substr(m_info.material_name.find(has_split_char));

                auto line_top_tsize = dc.GetMultiLineTextExtent(line_top);
                auto line_bottom_tsize = dc.GetMultiLineTextExtent(line_bottom);

                if (!show_kn) {
                    auto pot_top = wxPoint((libsize.x - line_top_tsize.x) / 2, (libsize.y - line_top_tsize.y) / 2 - line_top_tsize.y + FromDIP(6));
                    dc.DrawText(line_top, pot_top);


                    auto pot_bottom = wxPoint((libsize.x - line_bottom_tsize.x) / 2, (libsize.y - line_bottom_tsize.y) / 2 + FromDIP(4));
                    dc.DrawText(line_bottom, pot_bottom);
                }
                else {
                    auto pot_top = wxPoint((libsize.x - line_top_tsize.x) / 2, (libsize.y - line_top_tsize.y) / 2 - line_top_tsize.y - FromDIP(6));
                    dc.DrawText(line_top, pot_top);

                    auto pot_bottom = wxPoint((libsize.x - line_bottom_tsize.x) / 2, (libsize.y - line_bottom_tsize.y) / 2 - FromDIP(8));
                    dc.DrawText(line_bottom, pot_bottom);
                }


            }
            else {
                auto pot = wxPoint(0, 0);
                if (m_obj && show_k_value) {
                    pot = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 - FromDIP(9));
                } else {
                    pot = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 + FromDIP(3));
                }
                dc.DrawText(m_info.material_name, pot);
            }
        }

        //draw k&n
        if (m_obj && show_k_value) {
            if (show_kn) {
                wxString str_k = wxString::Format("K %1.3f", m_info.k);
                wxString str_n = wxString::Format("N %1.3f", m_info.n);
                dc.SetFont(::Label::Body_11);
                auto tsize = dc.GetMultiLineTextExtent(str_k);
                auto pot_k = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 - FromDIP(9) + tsize.y);
                dc.DrawText(str_k, pot_k);
            }
        }
    }

    if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY || m_info.is_empty) {
        auto tsize = dc.GetMultiLineTextExtent(_L("Empty"));
        auto pot = wxPoint((libsize.x - tsize.x) / 2, (libsize.y - tsize.y) / 2 + FromDIP(3));
        dc.DrawText(_L("Empty"), pot);
    }

    render_reach_tag(dc, libsize);
}

void AMSLib::doRender(wxDC &dc)
{
    if (m_ams_model == AMSModel::AMS_LITE || m_ext_type == AMSModelOriginType::LITE_EXT) {
        render_lite_lib(dc);
    }
    else {
        render_generic_lib(dc);
    }
}

void AMSLib::render_lite_lib(wxDC& dc)
{
    wxSize size = GetSize();
    auto libsize = AMS_LITE_CAN_LIB_SIZE;
    ScalableBitmap tray_bitmap, tray_bitmap_hover, tray_bitmap_selected;
    if (m_ams_model == AMSModel::AMS_LITE){
        tray_bitmap = (m_can_index <= 1) ? m_bitmap_extra_tray_left : m_bitmap_extra_tray_right;
        tray_bitmap_hover = (m_can_index <= 1) ? m_bitmap_extra_tray_left_hover : m_bitmap_extra_tray_right_hover;
        tray_bitmap_selected = (m_can_index <= 1) ? m_bitmap_extra_tray_left_selected : m_bitmap_extra_tray_right_selected;
    }
    else{
        tray_bitmap = m_bitmap_extra_tray_mid;
        tray_bitmap_hover = m_bitmap_extra_tray_mid_hover;
        tray_bitmap_selected = m_bitmap_extra_tray_mid_selected;
    }

    auto   tmp_lib_colour    = m_info.material_colour;
    change_the_opacity(tmp_lib_colour);

    auto   temp_bitmap_third = m_bitmap_editable_light;
    auto   temp_bitmap_brand = m_bitmap_readonly_light;

    //draw road


    dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 2, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));

    if (m_pass_road) {
        dc.SetPen(wxPen(m_info.material_colour, 4, wxPENSTYLE_SOLID));
    }

    if (m_lite_top_row) {
        dc.DrawLine(size.x / 2, size.y / 2, size.x / 2, size.y);
    }
    else {
        dc.DrawLine(size.x / 2, size.y / 2, size.x / 2, 0);
    }

    //draw def background
    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR)));
    if (m_ams_model == AMSModel::EXT_AMS){
        dc.DrawRoundedRectangle(FromDIP(10), FromDIP(6), libsize.x - FromDIP(20), libsize.y - FromDIP(12), 0);
    }
    dc.DrawRoundedRectangle(FromDIP(10), FromDIP(10), libsize.x - FromDIP(20), libsize.y - FromDIP(20), 0);

    if (tmp_lib_colour.GetLuminance() < 0.6) {
        temp_bitmap_third = m_bitmap_editable_light;
        temp_bitmap_brand = m_bitmap_readonly_light;
    }
    else {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    if (m_info.material_remain < 50) {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    if (tmp_lib_colour.Alpha() == 0 && m_info.material_cols.size() <= 1) {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    // View-only mode forces the read-only (eye) icon even for third-party spools.
    if (m_view_only) {
        temp_bitmap_third = temp_bitmap_brand;
    }

    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
    if (m_info.material_cols.size() > 1) {
        wxRect color_rect(FromDIP(10), FromDIP(10), libsize.x - FromDIP(18), libsize.y - FromDIP(18));
        if (m_info.ctype == 0) {
            draw_rounded_filament_swatch(dc, color_rect, m_info.material_cols, true, 0);
        }
        else {
            int cols_size = m_info.material_cols.size();
            for (int i = 0; i < cols_size; i++) {
                dc.SetBrush(wxBrush(m_info.material_cols[i]));
                int x = color_rect.x + color_rect.width * i / cols_size;
                int next_x = color_rect.x + color_rect.width * (i + 1) / cols_size;
                dc.DrawRectangle(x, color_rect.y, next_x - x, color_rect.height);
            }
            dc.SetBrush(wxBrush(tmp_lib_colour));
        }
    }
    else if (m_info.material_colour.Alpha() < 255) {
        const wxRect color_rect(FromDIP(10), FromDIP(10), libsize.x - FromDIP(18), libsize.y - FromDIP(18));
        draw_rounded_filament_swatch(dc, color_rect, {m_info.material_colour}, false, 0);
    }
    else  {
        dc.SetBrush(wxBrush(tmp_lib_colour));
        if (m_ams_model == AMSModel::EXT_AMS) {
            dc.DrawRoundedRectangle(FromDIP(10), (size.y - libsize.y) / 2 + FromDIP(8), libsize.x - FromDIP(17), libsize.y - FromDIP(16), 0);
        }
        else{
            dc.DrawRoundedRectangle(FromDIP(10), (size.y - libsize.y) / 2 + FromDIP(10), libsize.x - FromDIP(17), libsize.y - FromDIP(20), 0);
        }

    }
    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
    dc.SetBrush(wxBrush(tmp_lib_colour));
    if (!m_disable_mode) {
        // edit icon
        if (m_info.material_state != AMSCanType::AMS_CAN_TYPE_EMPTY && m_info.material_state != AMSCanType::AMS_CAN_TYPE_NONE)
        {
            if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND || m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL)
                dc.DrawBitmap(temp_bitmap_third.bmp(), (size.x - temp_bitmap_third.GetBmpSize().x) / 2 + FromDIP(2), (size.y - FromDIP(18) - temp_bitmap_third.GetBmpSize().y));
            if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND)
                dc.DrawBitmap(temp_bitmap_brand.bmp(), (size.x - temp_bitmap_brand.GetBmpSize().x) / 2 + FromDIP(2), (size.y - FromDIP(18) - temp_bitmap_brand.GetBmpSize().y));
        }
    }

    // selected & hover
    if (m_selected) {
        dc.DrawBitmap(tray_bitmap_selected.bmp(), (size.x - tray_bitmap_selected.GetBmpSize().x) / 2, (size.y - tray_bitmap_selected.GetBmpSize().y) / 2);
    }
    else if (!m_selected && m_hover) {
        dc.DrawBitmap(tray_bitmap_hover.bmp(), (size.x - tray_bitmap_hover.GetBmpSize().x) / 2, (size.y - tray_bitmap_hover.GetBmpSize().y) / 2);
    }
    else {
        dc.DrawBitmap(tray_bitmap.bmp(), (size.x - tray_bitmap.GetBmpSize().x) / 2, (size.y - tray_bitmap.GetBmpSize().y) / 2);
    }
}


void AMSLib::render_generic_lib(wxDC &dc)
{
    wxSize size = GetSize();
    auto   tmp_lib_colour = m_info.material_colour;
    change_the_opacity(tmp_lib_colour);

    auto   temp_bitmap_third = m_bitmap_editable_light;
    auto   temp_bitmap_brand = m_bitmap_readonly_light;

    //draw def background
    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
    dc.SetBrush(wxBrush(AMS_CONTROL_DEF_LIB_BK_COLOUR));
    dc.DrawRoundedRectangle(FromDIP(2), FromDIP(2), size.x - FromDIP(4), size.y - FromDIP(3), m_radius);

    if (tmp_lib_colour.GetLuminance() < 0.6) {
        temp_bitmap_third = m_bitmap_editable_light;
        temp_bitmap_brand = m_bitmap_readonly_light;
    }
    else {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    if (m_info.material_remain < 50) {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    if (tmp_lib_colour.Alpha() == 0) {
        temp_bitmap_third = m_bitmap_editable;
        temp_bitmap_brand = m_bitmap_readonly;
    }

    // View-only mode forces the read-only (eye) icon even for third-party spools.
    if (m_view_only) {
        temp_bitmap_third = temp_bitmap_brand;
    }

    dc.SetPen(wxPen(tmp_lib_colour, 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(tmp_lib_colour));

    //draw remain
    auto alpha = m_info.material_colour.Alpha();
    int height = size.y;
    int curr_height = height * float(m_info.material_remain * 1.0 / 100.0);
    if (curr_height != 0) { curr_height = std::max(curr_height, FromDIP(2)); }/*STUDIO-11323 too small to show, enlarge it*/
    dc.SetFont(::Label::Body_13);

    int top = height - curr_height;

    if (m_ams_model == EXT_AMS){
        wxRect color_rect(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(1));
        const bool multi_color = (m_info.ctype == 0 || m_info.ctype == 1) && m_info.material_cols.size() > 1;
        if (multi_color) {
            if (m_info.ctype == 0) {
                draw_rounded_filament_swatch(dc, color_rect, m_info.material_cols, true, m_radius - 1);
            }
            else {
                int cols_size = static_cast<int>(m_info.material_cols.size());
                for (int i = 0; i < cols_size; i++) {
                    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
                    dc.SetBrush(wxBrush(m_info.material_cols[i]));
                    int x      = color_rect.x + color_rect.width * i / cols_size;
                    int next_x = color_rect.x + color_rect.width * (i + 1) / cols_size;
                    dc.DrawRectangle(x, color_rect.y, next_x - x, color_rect.height);
                }
            }
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            dc.SetBrush(wxBrush(tmp_lib_colour));
        }
        else if (alpha < 255) {
            draw_rounded_filament_swatch(dc, color_rect, {m_info.material_colour}, false, m_radius - 1);
        }
        else {
            dc.DrawRoundedRectangle(color_rect.x, color_rect.y, color_rect.width, color_rect.height, m_radius - 1);
        }

        if (!m_disable_mode) {
            // edit icon
            if (m_info.material_state != AMSCanType::AMS_CAN_TYPE_EMPTY && m_info.material_state != AMSCanType::AMS_CAN_TYPE_NONE) {
                if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND || m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL)
                    dc.DrawBitmap(temp_bitmap_third.bmp(), (size.x - temp_bitmap_third.GetBmpSize().x) / 2, (size.y - FromDIP(10) - temp_bitmap_third.GetBmpSize().y));
                if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND)
                    dc.DrawBitmap(temp_bitmap_brand.bmp(), (size.x - temp_bitmap_brand.GetBmpSize().x) / 2, (size.y - FromDIP(10) - temp_bitmap_brand.GetBmpSize().y));
            }
        }

        dc.SetPen(wxPen(wxColour(130, 130, 128), 1, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
        dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(1), m_radius);
#else
        dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(1), m_radius);
#endif
        if (m_selected) {
            dc.SetPen(wxPen(AMS_CONTROL_BRAND_COLOUR, 3, wxPENSTYLE_SOLID));
            //dc.SetPen(wxPen(tmp_lib_colour, 2, wxPENSTYLE_SOLID));
            if (tmp_lib_colour.Alpha() == 0) {
                dc.SetPen(wxPen(wxColour(tmp_lib_colour.Red(), tmp_lib_colour.Green(), tmp_lib_colour.Blue(), 128), 3, wxPENSTYLE_SOLID));
            }
            dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
            dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(2), 0);
#else
            dc.DrawRoundedRectangle(0, 0, size.x, size.y, m_radius);
#endif

            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            dc.SetBrush(wxBrush(tmp_lib_colour));
        }

        if (!m_selected && m_hover) {
            dc.SetPen(wxPen(AMS_CONTROL_BRAND_COLOUR, 3, wxPENSTYLE_SOLID));
            dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
            dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(2), 0);
#else
            dc.DrawRoundedRectangle(0, 0, size.x, size.y, m_radius);
#endif
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            dc.SetBrush(wxBrush(tmp_lib_colour));
        }
        return;
    }

    if (curr_height >= FromDIP(1)) {

        //gradient
        if (m_info.material_cols.size() > 1) {
            //gradient
            if (m_info.ctype == 0) {
                // Match the single-color fill's inset and rounded outline, including at partial remaining levels.
                const wxRect color_rect(FromDIP(2), FromDIP(1) + top, size.x - FromDIP(4), curr_height);
                draw_rounded_filament_swatch(dc, color_rect, m_info.material_cols, true, m_radius - 1);
            }
            else {
                //multicolour
                auto left = FromDIP(2);
                int gwidth = std::round(float(size.x - FromDIP(4)) / m_info.material_cols.size());
                for (int i = 0; i < m_info.material_cols.size(); i++) {
                    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
                    dc.SetBrush(wxBrush(m_info.material_cols[i]));
                    if (i == 0 || i == m_info.material_cols.size() - 1) {
#ifdef __APPLE__
                        dc.DrawRoundedRectangle(left + gwidth * i - FromDIP(1), height - curr_height, gwidth, curr_height, m_radius);
#else
                        dc.DrawRoundedRectangle(left + gwidth * i, height - curr_height, gwidth, curr_height, m_radius - 1);
#endif
                        //add rectangle
                        int dr_gwidth = std::round(gwidth * 0.6);
                        if (i == 0) {
                            dc.DrawRectangle(left + gwidth - dr_gwidth, height - curr_height, dr_gwidth, curr_height);
                        }
                        else {
                            dc.DrawRectangle(left + gwidth*i, height - curr_height, dr_gwidth, curr_height);
                        }
                    }
                    else {
                        dc.DrawRectangle(left + gwidth * i, height - curr_height, gwidth, curr_height);
                    }
                }
                //reset pen and brush
                if (m_selected || m_hover) {
                    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
                    dc.SetBrush(wxBrush(tmp_lib_colour));
                }
                else {
                    dc.SetPen(wxPen(tmp_lib_colour, 1, wxPENSTYLE_SOLID));
                    dc.SetBrush(wxBrush(tmp_lib_colour));
                }
            }
        }
        else if (alpha < 255) {
            const wxRect color_rect(FromDIP(2), FromDIP(1) + top, size.x - FromDIP(4), curr_height);
            draw_rounded_filament_swatch(dc, color_rect, {m_info.material_colour}, false, m_radius - 1);
        }
        else {
            dc.DrawRoundedRectangle(FromDIP(2), FromDIP(1) + top, size.x - FromDIP(4), curr_height, m_radius - 1);
        }
    }

    if (top > 2) {
        if (curr_height >= FromDIP(1)) {
            //dc.DrawLine(FromDIP(2), top, size.x - FromDIP(4), top);
            if (alpha != 255 && alpha != 254) {
                dc.SetPen(wxPen(*wxWHITE));
                dc.SetBrush(wxBrush(*wxWHITE));
#ifdef __APPLE__
                dc.DrawRoundedRectangle(FromDIP(2), FromDIP(1) , size.x - FromDIP(4), top, m_radius);
#else
                dc.DrawRoundedRectangle(FromDIP(2), FromDIP(1) , size.x - FromDIP(4), top, m_radius - 1);
#endif
            }
            if (tmp_lib_colour.Red() > 238 && tmp_lib_colour.Green() > 238 && tmp_lib_colour.Blue() > 238) {
                dc.SetPen(wxPen(wxColour(130, 129, 128), 1, wxPENSTYLE_SOLID));
                dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
                if (m_info.material_cols.size() <= 1){
                    dc.DrawLine(FromDIP(2), top, size.x - FromDIP(4), top);
                }
            }
        }
        else {
            dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
            if (tmp_lib_colour.Red() > 238 && tmp_lib_colour.Green() > 238 && tmp_lib_colour.Blue() > 238) {
                dc.SetPen(wxPen(wxColour(130, 129, 128), 2, wxPENSTYLE_SOLID));
            }
            else {
                dc.SetPen(wxPen(tmp_lib_colour, 2, wxPENSTYLE_SOLID));
            }

#ifdef __APPLE__
            dc.DrawLine(FromDIP(5), FromDIP(4) + height - FromDIP(2), size.x - FromDIP(5), FromDIP(4) + height - FromDIP(2));
            dc.DrawLine(FromDIP(6), FromDIP(4) + height - FromDIP(1), size.x - FromDIP(6), FromDIP(4) + height - FromDIP(1));
#else
            //dc.DrawLine(FromDIP(2), FromDIP(0 + height), FromDIP(size.x - 4), FromDIP(height));
            dc.DrawLine(FromDIP(2), height - FromDIP(1), size.x - FromDIP(4), height - FromDIP(1));
#endif
        }
    }

    //border
    dc.SetPen(wxPen(wxColour(130, 130, 128), 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
    dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(1), m_radius);
#else
    dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(1), m_radius);
#endif

    if (m_selected) {
        dc.SetPen(wxPen(AMS_CONTROL_BRAND_COLOUR, 3, wxPENSTYLE_SOLID));
        //dc.SetPen(wxPen(tmp_lib_colour, 3, wxPENSTYLE_SOLID));
        if (tmp_lib_colour.Alpha() == 0) {
            dc.SetPen(wxPen(wxColour(tmp_lib_colour.Red(), tmp_lib_colour.Green(), tmp_lib_colour.Blue(), 128), 3, wxPENSTYLE_SOLID));
        }
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
            dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(2), 0);
#else
            dc.DrawRoundedRectangle(0, 0, size.x, size.y, m_radius);
#endif
        dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
        dc.SetBrush(wxBrush(tmp_lib_colour));
    }

    if (!m_selected && m_hover) {
        dc.SetPen(wxPen(AMS_CONTROL_BRAND_COLOUR, 3, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
#ifdef __APPLE__
            dc.DrawRoundedRectangle(FromDIP(1), FromDIP(1), size.x - FromDIP(2), size.y - FromDIP(2), 0);
#else
            dc.DrawRoundedRectangle(0, 0, size.x, size.y, m_radius);
#endif
        dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
        dc.SetBrush(wxBrush(tmp_lib_colour));
    }

    if (!m_disable_mode) {
        // edit icon
        if (m_info.material_state != AMSCanType::AMS_CAN_TYPE_EMPTY && m_info.material_state != AMSCanType::AMS_CAN_TYPE_NONE)
        {
            if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_THIRDBRAND || m_info.material_state == AMSCanType::AMS_CAN_TYPE_VIRTUAL)
                dc.DrawBitmap(temp_bitmap_third.bmp(), (size.x - temp_bitmap_third.GetBmpSize().x) / 2, (size.y - FromDIP(10) - temp_bitmap_third.GetBmpSize().y));
            if (m_info.material_state == AMSCanType::AMS_CAN_TYPE_BRAND)
                dc.DrawBitmap(temp_bitmap_brand.bmp(), (size.x - temp_bitmap_brand.GetBmpSize().x) / 2, (size.y - FromDIP(10) - temp_bitmap_brand.GetBmpSize().y));
        }
    }
}

void AMSLib::on_pass_road(bool pass)
{
    if (m_pass_road != pass) {
        m_pass_road = pass;
        Refresh();
    }
}

wxString unit_automation_name(MachineObject* printer, int ams_id)
{
    if (printer)
        return printer->GetFilaSystem()->GetUnitLabelByPosition(ams_id);
    wxString label = wxGetApp().transition_tridid(ams_id * 4);
    while (!label.empty() && wxIsdigit(label.Last()))
        label.RemoveLast();
    return label;
}

wxString ams_unit_label(MachineObject* printer, int ams_id, int position)
{
    if (printer && printer->GetFilaSystem()) {
        if (const wxString label = printer->GetFilaSystem()->GetUnitLabelByPosition(ams_id); !label.empty())
            return label;
    }
    return position < 26 ? wxString(wxUniChar('A' + position)) : wxString::Format("%d", position + 1);
}

wxString slot_automation_name(MachineObject* printer, const std::string& ams_id, const std::string& slot_id)
{
    if (ams_id.empty() || slot_id.empty())
        return wxString();
    const int aid   = atoi(ams_id.c_str());
    const int tid   = atoi(slot_id.c_str());
    const int tools = printer ? printer->GetExtderSystem()->GetTotalExtderCount() : 1;
    if (printer) {
        if (printer->is_opcp_spool_holder(aid)) {
            // TRN %d is a tool's number for an external spool holder label.
            return tools > 1 ? wxString::Format(_L("Ext T%d"), VIRTUAL_TRAY_MAIN_ID - aid) : _L("Ext");
        }
        return printer->GetFilaSystem()->GetSlotLabelByPosition(aid, tid);
    }
    // A spool holder is one the app knows by Bambu's fixed 255/254 pair, or one the printer lists as
    // an external spool: a generic printer reports the holders it has, so a preset/device
    // extruder-count mismatch cannot misclassify one. Everything else is an AMS lane.
    if (devPrinterUtil::IsVirtualSlot(aid) || (printer && printer->get_external_virtual_tray(ams_id) != nullptr)) {
        if (tools < 2)
            return _L("Ext");
        if (aid == VIRTUAL_TRAY_MAIN_ID)
            return _L("Ext-R");
        if (aid == VIRTUAL_TRAY_DEPUTY_ID)
            return _L("Ext-L");
        // TRN %d is a tool's number for an external spool holder label.
        return wxString::Format(_L("Ext T%d"), VIRTUAL_TRAY_MAIN_ID - aid);
    }
    return wxGetApp().transition_tridid(aid * 4 + tid);
}

namespace {
void set_automation_name(wxWindow* window, const wxString& name)
{
    if (name.empty() || window->GetName() == name)
        return;
    window->SetName(name);
    // Windows shows a window's text as its label, which would otherwise keep the name it was created with.
    window->SetLabel(name);
}
} // namespace

void name_slot_for_automation(wxWindow* window, MachineObject* printer, const std::string& ams_id, const std::string& slot_id)
{
    set_automation_name(window, slot_automation_name(printer, ams_id, slot_id));
}

void name_mapping_slot_for_automation(wxWindow* window, MachineObject* printer, int ams_id, int slot_id)
{
    // An AMS HT's id, 0x80 to 0x87, plus its one slot's is the tray id the picker draws by
    // transition_tridid.
    const bool ams_ht = !printer && ams_id >= 0x80 && ams_id <= 0x87;
    if (ams_ht)
        set_automation_name(window, wxGetApp().transition_tridid(ams_id + slot_id));
    else
        name_slot_for_automation(window, printer, std::to_string(ams_id), std::to_string(slot_id));
}

void AMSLib::UpdateInfo(Caninfo info, std::string ams_idx, bool refresh)
{
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;
    if (dev->get_selected_machine() && dev->get_selected_machine() != m_obj) {
        m_obj = dev->get_selected_machine();
    }
    m_info = info;
    m_ams_id = ams_idx;
    m_slot_id = info.can_id;
    name_slot_for_automation(this, m_obj, m_ams_id, m_slot_id);
    if (refresh) Refresh();
}

wxColour AMSLib::GetLibColour() { return m_info.material_colour; }

void AMSLib::OnSelected()
{
    if (!wxWindow::IsEnabled()) return;
    if (m_unable_selected) return;

    post_event(wxCommandEvent(EVT_AMS_ON_SELECTED));
    m_selected = true;
    Refresh();
}

void AMSLib::post_event(wxCommandEvent &&event)
{
    //int tray_id = atoi(m_ams_id.c_str()) * 4 + atoi(m_info.can_id.c_str());
    //event.SetString(m_info.can_id);
    event.SetString(m_slot_id);
    event.SetInt(std::stoi(m_ams_id));
    event.SetEventObject(m_parent);
    wxPostEvent(m_parent, event);
    event.Skip();
}

void AMSLib::UnSelected()
{
    m_selected = false;
    Refresh();
}

bool AMSLib::Enable(bool enable) { return wxWindow::Enable(enable); }

void AMSLib::set_reach_tag(const std::string& reach_tag)
{
    if (m_reach_tag == reach_tag)
        return;
    m_reach_tag = reach_tag;
    Refresh();
}

void AMSLib::msw_rescale()
{
    m_bitmap_editable = ScalableBitmap(this, "ams_editable", 14);
    m_bitmap_editable_light = ScalableBitmap(this, "ams_editable_light", 14);
    m_bitmap_readonly = ScalableBitmap(this, "ams_readonly", 14);
    m_bitmap_readonly_light = ScalableBitmap(this, "ams_readonly_light", 14);

    m_bitmap_extra_tray_left = ScalableBitmap(this, "extra_ams_tray_left", 72);
    m_bitmap_extra_tray_right = ScalableBitmap(this, "extra_ams_tray_right", 72);
    m_bitmap_extra_tray_mid = ScalableBitmap(this, "extra_ams_tray_mid", 72);

    m_bitmap_extra_tray_left_hover = ScalableBitmap(this, "extra_ams_tray_left_hover", 72);
    m_bitmap_extra_tray_right_hover = ScalableBitmap(this, "extra_ams_tray_right_hover", 72);
    m_bitmap_extra_tray_mid_hover = ScalableBitmap(this, "extra_ams_tray_mid_hover", 72);

    m_bitmap_extra_tray_left_selected = ScalableBitmap(this, "extra_ams_tray_left_selected", 72);
    m_bitmap_extra_tray_right_selected = ScalableBitmap(this, "extra_ams_tray_right_selected", 72);
    m_bitmap_extra_tray_mid_selected = ScalableBitmap(this, "extra_ams_tray_mid_selected", 72);

    Layout();
    Refresh();
}

/*************************************************
Description:AMSRoad
**************************************************/
AMSRoad::AMSRoad() : m_road_def_color(AMS_CONTROL_GRAY500), m_road_color(AMS_CONTROL_GRAY500) {}
AMSRoad::AMSRoad(wxWindow *parent, wxWindowID id, Caninfo info, int canindex, int maxcan, const wxPoint &pos, const wxSize &size)
    : AMSRoad()
{
    m_info     = info;
    m_canindex = canindex;
    // road type
    auto mode = AMSRoadMode::AMS_ROAD_MODE_END;
    if (m_canindex == 0 && maxcan == 1) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_NONE;
    } else if (m_canindex == 0 && maxcan > 1) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_END;
    } else if (m_canindex < (maxcan - 1)) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_LEFT_RIGHT;
    } else if (m_canindex == (maxcan - 1)) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_LEFT;
    } else if (m_canindex == -1 && maxcan == -1) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_VIRTUAL_TRAY;
    }
    else {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_NONE_ANY_ROAD;
    }

    for (int i = 1; i <= 5; i++) {
        ams_humidity_img.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_light", 32));
    }

    for (int i = 1; i <= 5; i++) {
        ams_humidity_img.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_dark", 32));
    }
    if (m_rode_mode != AMSRoadMode::AMS_ROAD_MODE_VIRTUAL_TRAY) {
        create(parent, id, pos, size);
    }
    else {
        wxSize virtual_size(size.x - 1, size.y + 2);
        create(parent, id, pos, virtual_size);

    }

    Bind(wxEVT_PAINT, &AMSRoad::paintEvent, this);
    wxWindow::SetBackgroundColour(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);

    Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
        if (m_canindex == 3 && m_show_humidity) {
            auto mouse_pos = ClientToScreen(e.GetPosition());
            auto rect = ClientToScreen(wxPoint(0, 0));

            if (mouse_pos.x > rect.x + GetSize().x - FromDIP(40) &&
                mouse_pos.y > rect.y + GetSize().y - FromDIP(40)) {
                wxCommandEvent show_event(EVT_AMS_SHOW_HUMIDITY_TIPS);
                wxPostEvent(GetParent()->GetParent(), show_event);
            }
        }
    });
}

void AMSRoad::create(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size) { wxWindow::Create(parent, id, pos, size); }

void AMSRoad::UpdateInfo(AMSinfo amsinfo, Caninfo info, int canindex, int maxcan)
{
    m_amsinfo = amsinfo;
    m_info     = info;
    m_canindex = canindex;
    if (m_canindex == 0 && maxcan == 1) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_END_ONLY;
    } else if (m_canindex == 0 && maxcan > 1) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_END;
    } else if (m_canindex < (maxcan - 1)) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_LEFT_RIGHT;
    } else if (m_canindex == (maxcan - 1)) {
        m_rode_mode = AMSRoadMode::AMS_ROAD_MODE_LEFT;
    }
    m_pass_rode_mode.push_back(AMSPassRoadMode::AMS_ROAD_MODE_NONE);
    Refresh();
}

void AMSRoad::OnVamsLoading(bool load, wxColour col /*= AMS_CONTROL_GRAY500*/)
{
    /*m_vams_loading = load;
    if(load)m_road_color = col;
    Refresh();*/
}

void AMSRoad::SetPassRoadColour(wxColour col) { m_road_color = col; }

void AMSRoad::SetMode(AMSRoadMode mode)
{
    m_rode_mode = mode;
    Refresh();
}

void AMSRoad::paintEvent(wxPaintEvent &evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSRoad::render(wxDC &dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({0, 0}, size, &dc, {0, 0});

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSRoad::doRender(wxDC &dc)
{
    wxSize size = GetSize();

    dc.SetPen(wxPen(m_road_def_color, 2, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
    // left mode
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_LEFT) { dc.DrawRoundedRectangle(-10, -10, size.x / 2 + 10, size.y * 0.6 + 10, 4); }

    // left right mode
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_LEFT_RIGHT) {
        dc.DrawLine(size.x / 2, 0, size.x / 2, size.y * 0.6 - FromDIP(1));
        dc.DrawLine(0, size.y * 0.6 - 1, size.x, size.y * 0.6 - FromDIP(1));
    }

    // end mode
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END) {
        dc.SetBrush(wxBrush(m_road_def_color));
        dc.DrawLine(size.x / 2, -1, size.x / 2, size.y * 0.6 - 1);
        dc.DrawLine(size.x / 2, size.y * 0.6, size.x / 2, size.y);
        dc.DrawLine(size.x / 2, size.y * 0.6 - 1, size.x, size.y * 0.6 - 1);
    }

    // end mode only
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END_ONLY) {
        dc.SetBrush(wxBrush(m_road_def_color));
        dc.DrawLine(size.x / 2, -1, size.x / 2, size.y * 0.6 - 1);
        dc.DrawLine(size.x / 2, size.y * 0.6, size.x / 2, size.y);
    }

    // end none
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_NONE) {
        dc.SetBrush(wxBrush(m_road_def_color));
        dc.DrawLine(size.x / 2, -1, size.x / 2, size.y * 0.6 - 1);
        dc.DrawLine(size.x / 2, size.y * 0.6, size.x / 2, size.y);
        // dc.DrawLine(size.x / 2, size.y * 0.6 - 1, size.x, size.y * 0.6 - 1);
    }

    //virtual road
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_VIRTUAL_TRAY) {
        dc.SetBrush(wxBrush(m_road_def_color));
        dc.DrawLine(size.x / 2, -1, size.x / 2, size.y - 1);
    }

    // mode none
    // if (m_pass_rode_mode.size() == 1 && m_pass_rode_mode[0] == AMSPassRoadMode::AMS_ROAD_MODE_NONE) return;

    if (m_road_color.Alpha() == 0) {dc.SetPen(wxPen(*wxWHITE, m_passroad_width, wxPENSTYLE_SOLID));}
    else {dc.SetPen(wxPen(m_road_color, m_passroad_width, wxPENSTYLE_SOLID));}

    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));

    // left pass mode
    for (auto pass_mode : m_pass_rode_mode) {
        switch (pass_mode) {
        case AMSPassRoadMode::AMS_ROAD_MODE_LEFT: dc.DrawRoundedRectangle(-10, -10, size.x / 2 + 10, size.y * 0.6 + 10, 4); break;

        case AMSPassRoadMode::AMS_ROAD_MODE_LEFT_RIGHT: dc.DrawLine(0, size.y * 0.6 - 1, size.x, size.y * 0.6 - 1); break;

        case AMSPassRoadMode::AMS_ROAD_MODE_END_TOP: dc.DrawLine(size.x / 2, -1, size.x / 2, size.y * 0.6 - 1); break;

        case AMSPassRoadMode::AMS_ROAD_MODE_END_BOTTOM: dc.DrawLine(size.x / 2, size.y * 0.6, size.x / 2, size.y); break;

        case AMSPassRoadMode::AMS_ROAD_MODE_END_RIGHT: dc.DrawLine(size.x / 2, size.y * 0.6 - 1, size.x, size.y * 0.6 - 1); break;

        default: break;
        }
    }

    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_VIRTUAL_TRAY && m_vams_loading) {
        dc.DrawLine(size.x / 2, -1, size.x / 2, size.y - 1);
    }

    // end mode
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END || m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END_ONLY) {
        dc.SetPen(wxPen(m_road_def_color, 2, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(m_road_def_color));
        dc.DrawRoundedRectangle(size.x * 0.37 / 2, size.y * 0.6 - size.y / 6, size.x * 0.63, size.y / 3, m_radius);
    }

    if (m_canindex == 3) /*To check, tao.wang*/{

        if (m_amsinfo.ams_humidity >= 1 && m_amsinfo.ams_humidity <= 5) {m_show_humidity = true;}
        else {m_show_humidity = false;}

        if (m_amsinfo.ams_humidity >= 1 && m_amsinfo.ams_humidity <= 5) {

            int hum_index = m_amsinfo.ams_humidity - 1;
            if (wxGetApp().dark_mode()) {
                hum_index += 5;
            }

            if (hum_index >= 0) {
                dc.DrawBitmap(ams_humidity_img[hum_index].bmp(), wxPoint(size.x - FromDIP(33), size.y - FromDIP(33)));
            }
        }
        else {
            //to do ...
        }
    }
}

void AMSRoad::UpdatePassRoad(int tag_index, AMSPassRoadType type, AMSPassRoadSTEP step) {}

void AMSRoad::OnPassRoad(std::vector<AMSPassRoadMode> prord_list)
{
    // AMS_ROAD_MODE_NONE, AMS_ROAD_MODE_LEFT, AMS_ROAD_MODE_LEFT_RIGHT, AMS_ROAD_MODE_END_TOP, AMS_ROAD_MODE_END_BOTTOM, AMS_ROAD_MODE_END_RIGHT,
    // AMS_ROAD_MODE_LEFT, AMS_ROAD_MODE_LEFT_RIGHT, AMS_ROAD_MODE_END,

    m_pass_rode_mode.clear();
    auto left_types       = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE, AMSPassRoadMode::AMS_ROAD_MODE_LEFT};
    auto left_right_types = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE, AMSPassRoadMode::AMS_ROAD_MODE_LEFT, AMSPassRoadMode::AMS_ROAD_MODE_LEFT_RIGHT};
    auto end_types        = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE, AMSPassRoadMode::AMS_ROAD_MODE_END_TOP, AMSPassRoadMode::AMS_ROAD_MODE_END_BOTTOM,
                                                  AMSPassRoadMode::AMS_ROAD_MODE_END_RIGHT};

    // left
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_LEFT) {
        for (auto i = 0; i < prord_list.size(); i++) {
            std::vector<AMSPassRoadMode>::iterator iter = std::find(left_types.begin(), left_types.end(), prord_list[i]);
            if (iter != left_types.end()) m_pass_rode_mode.push_back(prord_list[i]);

            if (prord_list[i] == AMSPassRoadMode::AMS_ROAD_MODE_NONE) {
                m_pass_rode_mode = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE};
                break;
            }
        }
    }

    // left right
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_LEFT_RIGHT) {
        for (auto i = 0; i < prord_list.size(); i++) {
            std::vector<AMSPassRoadMode>::iterator iter = std::find(left_right_types.begin(), left_right_types.end(), prord_list[i]);
            if (iter != left_right_types.end()) m_pass_rode_mode.push_back(prord_list[i]);

            if (prord_list[i] == AMSPassRoadMode::AMS_ROAD_MODE_NONE) {
                m_pass_rode_mode = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE};
                break;
            }
        }
    }

    // left end
    if (m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END || m_rode_mode == AMSRoadMode::AMS_ROAD_MODE_END_ONLY) {
        for (auto i = 0; i < prord_list.size(); i++) {
            std::vector<AMSPassRoadMode>::iterator iter = std::find(end_types.begin(), end_types.end(), prord_list[i]);
            if (iter != end_types.end()) m_pass_rode_mode.push_back(prord_list[i]);

            if (prord_list[i] == AMSPassRoadMode::AMS_ROAD_MODE_NONE) {
                m_pass_rode_mode = std::vector<AMSPassRoadMode>{AMSPassRoadMode::AMS_ROAD_MODE_NONE};
                break;
            }
        }
    }
}

/*************************************************
Description:AMSRoadUpPart
**************************************************/
AMSRoadUpPart::AMSRoadUpPart() : m_road_def_color(AMS_CONTROL_GRAY500), m_road_color(AMS_CONTROL_GRAY500) {}
AMSRoadUpPart::AMSRoadUpPart(wxWindow* parent, wxWindowID id, AMSinfo info, AMSModel model, const wxPoint& pos, const wxSize& size)
    : AMSRoadUpPart()
{
    m_amsinfo = info;
    // road type
    auto mode = AMSRoadMode::AMS_ROAD_MODE_END;
    m_ams_model = model;

    if (m_ams_model == AMSModel::GENERIC_AMS || m_ams_model == AMSModel::N3F_AMS || is_rack_ams_model(m_ams_model)){
        const int width = use_generic_ams_layout(m_ams_model)
            ? generic_ams_layout_width(this, static_cast<int>(m_amsinfo.cans.size()))
            : FromDIP(264);
        create(parent, id, pos, wxSize(width, FromDIP(34)));
    }
    else{
        const int road_h = m_ams_model == EXT_AMS ? FromDIP(30) : FromDIP(34);
        create(parent, id, pos, wxSize(FromDIP(78), road_h));
    }
    /*create(parent, id, pos, size);
    this->SetMinSize(AMS_SINGLE_CAN_SIZE);
    this->SetSize(AMS_SINGLE_CAN_SIZE);*/


    Bind(wxEVT_PAINT, &AMSRoadUpPart::paintEvent, this);
    wxWindow::SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));

}

void AMSRoadUpPart::create(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size) {
    wxWindow::Create(parent, id, pos, size);
    SetSize(size);
    SetMinSize(size);
    SetBackgroundColour(AMS_CONTROL_WHITE_COLOUR);
    Layout();
    Fit();
    Refresh();
}

void AMSRoadUpPart::UpdateInfo(AMSinfo amsinfo)
{
    if (m_amsinfo != amsinfo)
    {
        m_amsinfo = amsinfo;
        Refresh();
    }
}

void AMSRoadUpPart::OnVamsLoading(bool load, wxColour col /*= AMS_CONTROL_GRAY500*/)
{
    /*m_vams_loading = load;
    if(load)m_road_color = col;
    Refresh();*/
}

void AMSRoadUpPart::SetPassRoadColour(wxColour col)
{
    if (m_road_color != col)
    {
        m_road_color = col;
        Refresh();
    }
}

void AMSRoadUpPart::SetExternalStyle(const wxColour& colour, bool dotted)
{
    if (m_ext_colour == colour && m_ext_dotted == dotted)
        return;
    m_ext_colour = colour;
    m_ext_dotted = dotted;
    Refresh();
}

void AMSRoadUpPart::SetMode(AMSRoadShowMode mode)
{
    if (m_road_mode != mode)
    {
        m_road_mode = mode;
        Refresh();
    }
}

void AMSRoadUpPart::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

static wxColour _get_diff_clr(wxWindow *win, wxColour pen_clr) /*STUDIO-10093 get diff color*/
{
    if (!wxGetApp().dark_mode())
    {
        if (pen_clr.GetRGB() == wxWHITE->GetRGB())
        {
            static int default_distance = 20;
            pen_clr.Set(pen_clr.Red() - default_distance, pen_clr.Green() - default_distance, pen_clr.Blue() - default_distance, pen_clr.Alpha());
        }
    }

    if (pen_clr.Alpha() == 0)/*STUDIO-10249 Make the color visible*/
    {
        pen_clr.Set(pen_clr.Red(), pen_clr.Green(), pen_clr.Blue(), 150);
    }

    return pen_clr;
}

void AMSRoadUpPart::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSRoadUpPart::doRender(wxDC& dc)
{
    wxSize size = GetSize();
    const bool dark = wxGetApp().dark_mode();
    const int radius = FromDIP(10);
    const wxColour body = StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR);
    const wxColour panel = StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
    const wxColour edge = dark ? wxColour(86, 86, 98) : wxColour(214, 220, 228);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(panel));
    dc.DrawRectangle(0, 0, size.x, size.y);
    dc.SetBrush(wxBrush(body));
    dc.DrawRoundedRectangle(0, 0, size.x, size.y, radius);
    dc.DrawRectangle(0, 0, size.x, radius);
    dc.SetPen(wxPen(edge, 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
    dc.SetClippingRegion(0, std::max(0, size.y - radius), size.x, radius);
    dc.DrawRoundedRectangle(0, 0, size.x, size.y, radius);
    dc.DestroyClippingRegion();
    dc.DrawLine(0, 0, 0, std::max(0, size.y - radius));
    dc.DrawLine(size.x - 1, 0, size.x - 1, std::max(0, size.y - radius));

    //dc.SetPen(wxPen(m_road_def_color, 2, wxPENSTYLE_SOLID));
    dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 2, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));

    if (is_rack_ams_model(m_ams_model)) {
        // Rack AMS: every slot feeds its own rack nozzle, so only the centre line to the panel road is drawn.
        dc.DrawLine((size.x / 2), (0), (size.x / 2), (size.y));
        if ((m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_2 || m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_3) &&
            m_load_ams_index == atoi(m_amsinfo.ams_id.c_str()) && m_load_slot_index >= 0 && m_load_slot_index < (int)m_amsinfo.cans.size()) {
            dc.SetPen(wxPen(_get_diff_clr(this, m_amsinfo.cans[m_load_slot_index].material_colour), 4, wxPENSTYLE_SOLID));
            dc.DrawLine((size.x / 2), (0), (size.x / 2), (size.y));
        }
        return;
    }
    if (use_generic_ams_layout(m_ams_model)) {
        const int lane_count = static_cast<int>(m_amsinfo.cans.size());
        if (lane_count <= 0)
            return;

        const auto lane_centers = generic_ams_lane_centers(lane_count, size.x);
        const int height = FromDIP(21);
        for (const int lane_center : lane_centers)
            dc.DrawLine(lane_center, 0, lane_center, height);

        if (lane_centers.size() > 1)
            dc.DrawLine(lane_centers.front(), height, lane_centers.back(), height);
        dc.DrawLine(size.x / 2, height, size.x / 2, size.y);

        // The loading slot is named by its id, which an OPCP unit that lists only some slots draws elsewhere.
        const int load_position = m_amsinfo.can_position(std::to_string(m_load_slot_index));
        if (m_load_step != AMSPassRoadSTEP::AMS_ROAD_STEP_NONE && load_position >= 0) {
            const int lane_center = lane_centers[load_position];
            dc.SetPen(wxPen(_get_diff_clr(this, m_amsinfo.cans[load_position].material_colour), 4, wxPENSTYLE_SOLID));
            dc.DrawLine(lane_center, 0, lane_center, height);
            dc.DrawLine(std::min(lane_center, size.x / 2), height,
                        std::max(lane_center, size.x / 2), height);
            if (m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_2 ||
                m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_3)
                dc.DrawLine(size.x / 2, height, size.x / 2, size.y);
        }

        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(wxColour(194, 194, 194)));
        dc.DrawRectangle(size.x / 2 - FromDIP(14), height - FromDIP(5), FromDIP(28), FromDIP(10));
        return;
    }

    if ((m_ams_model == N3S_AMS || m_ams_model == EXT_AMS) && m_amsinfo.cans.size() != 4){
        if (m_ams_model == EXT_AMS)
            dc.SetPen(wxPen(m_ext_colour, FromDIP(2),
                            m_ext_dotted ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID));
        dc.DrawLine(((float)size.x / 2), (0), ((float)size.x / 2), (size.y));
        if (m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_2 || m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_3){
            dc.SetPen(wxPen(_get_diff_clr(this, m_amsinfo.cans[m_load_slot_index].material_colour), 4, wxPENSTYLE_SOLID));
            dc.DrawLine((size.x / 2), (0), (size.x / 2), (size.y));
        }
    }
    else{
        auto x_start = FromDIP(40);
        auto x = x_start;
        auto width = FromDIP(63);
        auto height = FromDIP(21);
        for (int i = 0; i < 4; i++){
            dc.DrawLine((x), (0), (x), (height));
            x += width;
        }
        x -= width;
        dc.DrawLine((x_start), (height), (x), (height));
        dc.DrawLine((size.x / 2), (height), (size.x / 2), (size.y));

        dc.SetPen(wxPen(_get_diff_clr(this, m_amsinfo.cans[m_load_slot_index].material_colour), 4, wxPENSTYLE_SOLID));
        auto temp = m_amsinfo;
        if (m_load_step != AMSPassRoadSTEP::AMS_ROAD_STEP_NONE){
            if (m_amsinfo.cans.size() <= m_load_slot_index || m_load_slot_index < 0){
                BOOST_LOG_TRIVIAL(trace) << "up road render error";
                return;
            }
            x = x_start + m_load_slot_index * width;
            dc.DrawLine((x), (0), (x), (height));
            if (x < size.x / 2){
                dc.DrawLine((x), (height), (size.x / 2), (height));
            }
            else {
                dc.DrawLine((size.x / 2), (height), (x), (height));
            }
            if(m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_2 || m_load_step == AMSPassRoadSTEP::AMS_ROAD_STEP_3){
                dc.DrawLine((size.x / 2), (height), (size.x / 2), (size.y));
            }
        }
        dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
        dc.SetBrush(wxBrush(wxColour(194, 194, 194)));
        //width = 0.11 * size.x, height = 0.294 * size.y;
        //dc.DrawRectangle((size.x - width) / 2, (16), (28), (10));
        //dc.DrawRectangle((size.x - width) / 2, (size.y * 0.62 - height / 2), (width), (height));
        dc.DrawRectangle(size.x / 2 - FromDIP(14), height - FromDIP(5), FromDIP(28), FromDIP(10));
    }
    // left mode
}

void AMSRoadUpPart::UpdatePassRoad(std::string ams_index, std::string slot_index, AMSPassRoadType type, AMSPassRoadSTEP step)
{
    int ams_idx = atoi(ams_index.c_str());
    int slot_idx = atoi(slot_index.c_str());
    if (m_load_ams_index == ams_idx && m_load_slot_index == slot_idx && m_load_step == step)
    {
        return;
    };

    m_load_ams_index  = ams_idx;
    m_load_slot_index = slot_idx;
    m_load_step = step;
    Refresh();
}

void AMSRoadUpPart::OnPassRoad(std::vector<AMSPassRoadMode> prord_list)
{
    // AMS_ROAD_MODE_NONE, AMS_ROAD_MODE_LEFT, AMS_ROAD_MODE_LEFT_RIGHT, AMS_ROAD_MODE_END_TOP, AMS_ROAD_MODE_END_BOTTOM, AMS_ROAD_MODE_END_RIGHT,
    // AMS_ROAD_MODE_LEFT, AMS_ROAD_MODE_LEFT_RIGHT, AMS_ROAD_MODE_END,
    //wait fill
}

void AMSRoadUpPart::msw_rescale() {
    Layout();
    Fit();
    Refresh();
}



/*************************************************
Description:AMSPreview
**************************************************/
AMSPreview::AMSPreview() {}

AMSPreview::AMSPreview(wxWindow* parent, wxWindowID id, AMSinfo amsinfo, AMSModel itemType, const wxPoint& pos, const wxSize& size) : AMSPreview()
{
    wxWindow::Create(parent, id, pos);
    if (itemType == AMSModel::GENERIC_AMS || itemType == AMSModel::AMS_LITE || itemType == AMSModel::N3F_AMS || is_rack_ams_model(itemType)) {
        if (itemType == AMSModel::GENERIC_AMS && use_generic_ams_layout(itemType))
            create(parent, id, pos, wxSize(generic_ams_preview_width(this, static_cast<int>(amsinfo.cans.size())), AMS_PREV_FOUR_SIZE.y));
        else
            create(parent, id, pos, AMS_PREV_FOUR_SIZE);
    }
    else {
        create(parent, id, pos, AMS_PREV_SINGLE_SIZE);
    }
    m_amsinfo = amsinfo;
    m_ams_item_type = itemType;
    //create(parent, id, pos, AMS_PREVIEW_SIZE);
    Bind(wxEVT_PAINT, &AMSPreview::paintEvent, this);
    Bind(wxEVT_ENTER_WINDOW, &AMSPreview::OnEnterWindow, this);
    Bind(wxEVT_LEAVE_WINDOW, &AMSPreview::OnLeaveWindow, this);
}

void AMSPreview::Open()
{
    m_open = true;
    Show();
}

void AMSPreview::Close()
{
    m_open = false;
    Hide();
}

void AMSPreview::UpdateInfo(AMSinfo amsinfo)
{
    if (m_amsinfo == amsinfo)
    {
        return;
    }

    m_amsinfo = amsinfo;
    m_ams_item_type = amsinfo.ams_type;

    if (m_ams_item_type == AMSModel::GENERIC_AMS && use_generic_ams_layout(m_ams_item_type)) {
        const wxSize generic_size(generic_ams_preview_width(this, static_cast<int>(m_amsinfo.cans.size())), AMS_PREV_FOUR_SIZE.y);
        SetSize(generic_size);
        SetMinSize(generic_size);
        SetMaxSize(generic_size);
    }
    else if (m_ams_item_type == AMSModel::GENERIC_AMS || m_ams_item_type == AMSModel::AMS_LITE || m_ams_item_type == AMSModel::N3F_AMS || is_rack_ams_model(m_ams_item_type)) {
        SetMinSize(AMS_PREV_FOUR_SIZE);
        SetMaxSize(AMS_PREV_FOUR_SIZE);
    } else {
        SetMinSize(AMS_PREV_SINGLE_SIZE);
        SetMaxSize(AMS_PREV_SINGLE_SIZE);
    }

    Refresh();
}

void AMSPreview::create(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size)
{
    m_ts_bitmap_cube = ScalableBitmap(this, "ts_bitmap_cube", 12);
    m_ts_bitmap_cube_dark = ScalableBitmap(this, "ts_bitmap_cube_dark", 12);

    m_four_slot_bitmap = ScalableBitmap(this, "four_slot_ams_item", 32);
    m_four_slot_bitmap_dark = ScalableBitmap(this, "four_slot_ams_item_dark", 32);

    m_single_slot_bitmap = ScalableBitmap(this, "single_slot_ams_item", 32);
    m_single_slot_bitmap_dark = ScalableBitmap(this, "single_slot_ams_item_dark", 32);

    SetMinSize(size);
    SetMaxSize(size);
    Refresh();
}

void AMSPreview::OnEnterWindow(wxMouseEvent &evt)
{
    // m_hover = true;
    // Refresh();
}

void AMSPreview::OnLeaveWindow(wxMouseEvent &evt)
{
    // m_hover = false;
    // Refresh();
}

bool AMSPreview::IsSelected() const
{
    return m_selected;
}

void AMSPreview::OnSelected()
{
    if (!wxWindow::IsEnabled()) { return; }
    m_selected = true;
    Refresh();
}

void AMSPreview::UnSelected()
{
    m_selected = false;
    Refresh();
}

bool AMSPreview::Enable(bool enable) { return wxWindow::Enable(enable); }

void AMSPreview::paintEvent(wxPaintEvent &evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSPreview::render(wxDC &dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y, 24);
    memdc.SelectObject(bmp);
    memdc.Blit({0, 0}, size, &dc, {0, 0});

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSPreview::doRender(wxDC &dc)
{
    wxSize size = GetSize();
    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));

    // draw background
    if (wxGetApp().dark_mode())
    {
        dc.SetBrush(StateColor::darkModeColorFor(*wxWHITE));
    }
    else
    {
        dc.SetBrush(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
    }
    dc.DrawRoundedRectangle(0, 0, size.x, size.y, 0);

    // draw container
    auto color = *wxWHITE;
    dc.SetBrush(StateColor::darkModeColorFor(color));
    dc.DrawRoundedRectangle(0, 0, size.x, size.y, FromDIP(3));

    auto left = 0;
    if (is_rack_ams_model(m_ams_item_type)) {
        renderMultiRowGrid(dc, size);
    }
    // Generic AMS previews use the same normalized lane centers as the card row and connector.
    else if (m_ams_item_type == AMSModel::GENERIC_AMS && use_generic_ams_layout(m_ams_item_type)) {
        const int lane_count = static_cast<int>(m_amsinfo.cans.size());
        const auto lane_centers = generic_ams_lane_centers(lane_count, size.x);
        const int cube_width = FromDIP(9);
        const int cube_height = FromDIP(14);

        for (int lane = 0; lane < lane_count; ++lane) {
            const Caninfo &can = m_amsinfo.cans[lane];
            const int cube_left = lane_centers[lane] - cube_width / 2;
            const int cube_top = (size.y - cube_height) / 2;
            wxRect rect(cube_left, cube_top, cube_width, cube_height);

            if (can.material_colour.Alpha() == 0) {
                if (wxGetApp().dark_mode())
                    dc.DrawBitmap(m_ts_bitmap_cube_dark.bmp(), cube_left - FromDIP(1), (size.y - m_ts_bitmap_cube_dark.GetBmpHeight()) / 2);
                else
                    dc.DrawBitmap(m_ts_bitmap_cube.bmp(), cube_left - FromDIP(1), (size.y - m_ts_bitmap_cube.GetBmpHeight()) / 2);
            }
            else if (can.material_state == AMSCanType::AMS_CAN_TYPE_EMPTY) {
                dc.SetPen(wxPen(wxColor(0, 0, 0)));
                dc.DrawLine(rect.GetRight() - FromDIP(1), rect.GetTop() + FromDIP(1),
                            rect.GetLeft() + FromDIP(1), rect.GetBottom() - FromDIP(1));
            }
            else {
                wxColour color = can.material_colour;
                change_the_opacity(color);
                dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
                dc.SetBrush(wxBrush(color));
                dc.DrawRoundedRectangle(rect, 2);
            }
        }
    }
    // four slot
    else if (m_ams_item_type != AMSModel::EXT_AMS && m_ams_item_type != AMSModel::N3S_AMS){
        left =  FromDIP(8);
        for (std::vector<Caninfo>::iterator iter = m_amsinfo.cans.begin(); iter != m_amsinfo.cans.end(); iter++) {

            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));

            if (wxWindow::IsThisEnabled()) {
                wxColour color = iter->material_colour;
                change_the_opacity(color);
                dc.SetBrush(wxBrush(color));
            }
            else {
                dc.SetBrush(AMS_CONTROL_DISABLE_COLOUR);
            }
            if (iter->material_cols.size() > 1) {
                if (iter->ctype == 0) {
                    const wxRect rect(left, (size.y - AMS_ITEM_CUBE_SIZE.y) / 2, AMS_ITEM_CUBE_SIZE.x, AMS_ITEM_CUBE_SIZE.y);
                    draw_rounded_filament_swatch(dc, rect, iter->material_cols, true, 0);
                }
                else {
                    int cols_size = iter->material_cols.size();
                    for (int i = 0; i < cols_size; i++) {
                        dc.SetBrush(wxBrush(iter->material_cols[i]));
                        int x = left + AMS_ITEM_CUBE_SIZE.x * i / cols_size;
                        dc.DrawRectangle(x, (size.y - AMS_ITEM_CUBE_SIZE.y) / 2, AMS_ITEM_CUBE_SIZE.x / cols_size, AMS_ITEM_CUBE_SIZE.y);
                    }
                }
            }
            else {
                if (iter->material_colour.Alpha() == 0) {
                    if (wxGetApp().dark_mode())
                    {
                        dc.DrawBitmap(m_ts_bitmap_cube_dark.bmp(), left - FromDIP(1), (size.y - m_ts_bitmap_cube_dark.GetBmpHeight()) / 2);
                    }
                    else
                    {
                        dc.DrawBitmap(m_ts_bitmap_cube.bmp(), left - FromDIP(1), (size.y - m_ts_bitmap_cube.GetBmpHeight()) / 2);
                    }
                }
                else {
                    wxRect rect(left, (size.y - AMS_ITEM_CUBE_SIZE.y) / 2, AMS_ITEM_CUBE_SIZE.x, AMS_ITEM_CUBE_SIZE.y);
                    if (iter->material_state == AMSCanType::AMS_CAN_TYPE_EMPTY || iter->is_empty) {
                        dc.SetPen(wxPen(wxColor(0, 0, 0)));
                        dc.DrawLine(rect.GetRight() - FromDIP(1), rect.GetTop() + FromDIP(1), rect.GetLeft() + FromDIP(1), rect.GetBottom() - FromDIP(1));
                    }
                    else {
                        dc.DrawRoundedRectangle(rect, 2);
                    }
                }
            }
            left += AMS_ITEM_CUBE_SIZE.x;
        }

        //auto pot = wxPoint((size.x - m_four_slot_bitmap.GetBmpSize().x) / 2, (size.y - m_four_slot_bitmap.GetBmpSize().y) / 2);
        if (wxGetApp().dark_mode())
        {
            dc.DrawBitmap(m_four_slot_bitmap_dark.bmp(), wxPoint(0, 0));
        }
        else
        {
            dc.DrawBitmap(m_four_slot_bitmap.bmp(), wxPoint(0, 0));
        }

    }

    //single slot
    else if (m_amsinfo.cans.size() == 1) {
        auto iter = m_amsinfo.cans[0];
        // ORCA dont add additional background. four tray already doesnt use one
        //dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
        //dc.SetBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR));
        //wxSize rec_size = wxSize(FromDIP(16), FromDIP(24));
        //dc.DrawRoundedRectangle((size.x - rec_size.x) / 2, (size.y - rec_size.y) / 2, rec_size.x, rec_size.y, FromDIP(2));
        if (iter.material_cols.size() > 1)
        {
            const wxSize swatch_size = m_ams_item_type == AMSModel::N3S_AMS ? AMS_ITEM_CUBE_SIZE : AMS_ITEM_CUBE_SIZE2;
            const wxRect rect((size.x - swatch_size.x) / 2, (size.y - swatch_size.y) / 2, swatch_size.x, swatch_size.y);
            const int radius = m_ams_item_type == AMSModel::N3S_AMS ? 0 : FromDIP(3);
            draw_rounded_filament_swatch(dc, rect, iter.material_cols, iter.ctype == 0, radius);
        }
        else {
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            dc.SetBrush(iter.material_colour);
            //dc.SetBrush(*wxGREEN);
            if (m_ams_item_type == AMSModel::N3S_AMS) {
                auto rect = wxRect(((size.x - AMS_ITEM_CUBE_SIZE.x) / 2), ((size.y - AMS_ITEM_CUBE_SIZE.y) / 2), (AMS_ITEM_CUBE_SIZE.x), (AMS_ITEM_CUBE_SIZE.y));
                dc.DrawRoundedRectangle(rect, 0);
            } else {
                auto rect = wxRect(((size.x - AMS_ITEM_CUBE_SIZE2.x) / 2), ((size.y - AMS_ITEM_CUBE_SIZE2.y) / 2), (AMS_ITEM_CUBE_SIZE2.x), (AMS_ITEM_CUBE_SIZE2.y));
                dc.DrawRoundedRectangle(rect, FromDIP(3));
            }
        }

        if (m_ams_item_type == AMSModel::N3S_AMS) {
            //auto pot = wxPoint(((size.x - m_single_slot_bitmap.GetBmpSize().x) / 2), ((size.y - m_single_slot_bitmap.GetBmpSize().y) / 2));
            if (wxGetApp().dark_mode())
            {
                dc.DrawBitmap(m_single_slot_bitmap_dark.bmp(), wxPoint(0, 0));
            }
            else
            {
                dc.DrawBitmap(m_single_slot_bitmap.bmp(), wxPoint(0, 0));
            }

        }
        if (((iter.material_colour.Red() >= 238 && iter.material_colour.Green() >= 238 && iter.material_colour.Blue() >= 238)
            || iter.material_colour.Alpha() == 0) && m_ams_item_type == AMSModel::EXT_AMS) {
            dc.SetPen(wxPen(AMS_CONTROL_GRAY500));
            dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
            auto rect = wxRect(((size.x - AMS_ITEM_CUBE_SIZE2.x) / 2), ((size.y - AMS_ITEM_CUBE_SIZE2.y) / 2), (AMS_ITEM_CUBE_SIZE2.x), (AMS_ITEM_CUBE_SIZE2.y));
            dc.DrawRoundedRectangle(rect, FromDIP(3));
        }
    }
    auto border_colour = AMS_CONTROL_BRAND_COLOUR;
    if (!wxWindow::IsEnabled()) { border_colour = AMS_CONTROL_DISABLE_COLOUR; }

    if (m_hover) {
        dc.SetPen(wxPen(border_colour, 1));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
        dc.DrawRoundedRectangle(0, 0, size.x, size.y, 3);

    }

    if (m_selected) {
        dc.SetPen(wxPen(border_colour, 1));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
        dc.DrawRoundedRectangle(0, 0, size.x, size.y, 3);
    }
}

// Rack AMS preview: slots in rows as Bambu Studio's AMSPreview::renderMultiRowGrid
// (its drying/dryable-zone styling is left out, every slot is drawn with its colour or as empty).
void AMSPreview::renderMultiRowGrid(wxDC &dc, const wxSize &size)
{
    const auto rows = rack_ams_slot_rows(m_amsinfo.cans.size());
    const int pad       = FromDIP(2);
    const int gap       = FromDIP(2);
    const int row_count = static_cast<int>(rows.size());
    const int row_h     = (size.y - 2 * pad - (row_count - 1) * gap) / row_count;

    int y = pad;
    for (const auto &row : rows) {
        const int col_count = static_cast<int>(row.size());
        if (col_count == 0) { y += row_h + gap; continue; }
        const int col_w = (size.x - 2 * pad - (col_count - 1) * gap) / col_count;
        const int row_w = col_count * col_w + (col_count - 1) * gap;
        int x = pad + (size.x - 2 * pad - row_w) / 2;

        for (int slot_id : row) {
            wxRect cell(x, y, col_w, row_h);
            // rows hold slot positions in m_amsinfo.cans, as AmsItem::create uses them
            const Caninfo *can = (slot_id >= 0 && slot_id < (int)m_amsinfo.cans.size()) ? &m_amsinfo.cans[slot_id] : nullptr;
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            if (can && can->material_colour.Alpha() != 0 && can->material_state != AMSCanType::AMS_CAN_TYPE_EMPTY) {
                dc.SetBrush(wxBrush(can->material_colour));
            } else {
                dc.SetBrush(wxBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR)));
            }
            dc.DrawRoundedRectangle(cell, FromDIP(2));
            dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 1));
            dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
            dc.DrawRoundedRectangle(cell, FromDIP(2));
            x += col_w + gap;
        }
        y += row_h + gap;
    }
}

void AMSPreview::msw_rescale()
{
    m_ts_bitmap_cube.msw_rescale();
    m_ts_bitmap_cube_dark.msw_rescale();
    m_four_slot_bitmap.msw_rescale();
    m_four_slot_bitmap_dark.msw_rescale();
    m_single_slot_bitmap.msw_rescale();
    m_single_slot_bitmap_dark.msw_rescale();

    Refresh();
}


/*************************************************
Description:AMSHumidity
**************************************************/

AMSHumidity::AMSHumidity() {}
AMSHumidity::AMSHumidity(wxWindow* parent, wxWindowID id, AMSinfo info, const wxPoint& pos, const wxSize& size)
    : AMSHumidity()
{
    create(parent, id, pos, wxDefaultSize);

    for (int i = 1; i <= 5; i++) { ams_humidity_imgs.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_light", 20));}
    for (int i = 1; i <= 5; i++) { ams_humidity_dark_imgs.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_dark", 20));}
    for (int i = 1; i <= 5; i++) { ams_humidity_no_num_imgs.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_no_num_light", 16)); }
    for (int i = 1; i <= 5; i++) { ams_humidity_no_num_dark_imgs.push_back(ScalableBitmap(this, "hum_level" + std::to_string(i) + "_no_num_dark", 16)); }

    ams_sun_img = ScalableBitmap(this, "ams_drying", 20);
    ams_drying_img = ScalableBitmap(this, "ams_is_drying", 20);

    Bind(wxEVT_PAINT, &AMSHumidity::paintEvent, this);
    //wxWindow::SetBackgroundColour(AMS_CONTROL_DEF_HUMIDITY_BK_COLOUR);

    Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {

        int humidity_display_idx = m_amsinfo.get_humidity_display_idx();
        if (1 <= humidity_display_idx && humidity_display_idx <= 5) {
            auto mouse_pos = ClientToScreen(e.GetPosition());
            auto rect = ClientToScreen(wxPoint(0, 0));

            if (mouse_pos.x > rect.x &&
                mouse_pos.y > rect.y) {
                wxCommandEvent show_event(EVT_AMS_SHOW_HUMIDITY_TIPS);

                uiAmsHumidityInfo *info = new uiAmsHumidityInfo;
                info->ams_id            = m_amsinfo.ams_id;
                info->ams_type          = m_amsinfo.ams_type;
                info->humidity_display_idx = m_amsinfo.get_humidity_display_idx();
                info->humidity_percent  = m_amsinfo.humidity_raw;
                info->left_dry_time     = m_amsinfo.left_dray_time;
                info->current_temperature = m_amsinfo.current_temperature;
                show_event.SetClientData(info);
                wxPostEvent(GetParent()->GetParent(), show_event);
            }
        }
        });

    UpdateInfo(info);
}

void AMSHumidity::create(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size) {
    wxWindow::Create(parent, id, pos, size);
    SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));
}


void AMSHumidity::UpdateInfo(AMSinfo amsinfo)
{
    if (!amsinfo.ams_id.empty()) {
        DeviceManager*   devices = wxGetApp().getDeviceManager();
        const wxString unit    = unit_automation_name(devices ? devices->get_selected_machine() : nullptr, atoi(amsinfo.ams_id.c_str()));
        // Not translated, as automation's names are not: "A humidity".
        set_automation_name(this, unit.empty() ? wxString() : unit + " humidity");
    }
    if (m_amsinfo != amsinfo)
    {
        m_amsinfo = amsinfo;
        update_size();
        Refresh();
    }
}

void AMSHumidity::update_size()
{
    wxSize size;
    if (m_amsinfo.ams_type == AMSModel::GENERIC_AMS) {
        size = AMS_HUMIDITY_NO_PERCENT_SIZE;
    } else {
        size = AMS_HUMIDITY_SIZE;
    }

    if (!m_amsinfo.support_drying()) { size.x -= AMS_HUMIDITY_DRY_WIDTH; }

    SetMaxSize(size);
    SetMinSize(size);
    SetSize(size);
}


void AMSHumidity::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AMSHumidity::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AMSHumidity::doRender(wxDC& dc)
{
    wxSize size = GetSize();

    dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR)));

    // left mode
    int humidity_display_idx = m_amsinfo.get_humidity_display_idx();
    if (1 <= humidity_display_idx && humidity_display_idx <= 5) {
        //background
        dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
        dc.SetBrush(wxBrush(StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR)));
        dc.DrawRoundedRectangle(0, 0, (size.x), (size.y), (size.y / 2));

        wxPoint pot;
        if (m_amsinfo.ams_type == AMSModel::GENERIC_AMS) /*image with stage*/
        {
            ScalableBitmap hum_img;
            if (!wxGetApp().dark_mode()) {
                hum_img = ams_humidity_imgs[humidity_display_idx - 1];
            } else {
                hum_img = ams_humidity_dark_imgs[humidity_display_idx - 1];
            }

            pot = wxPoint((size.x - hum_img.GetBmpWidth()) / 2, ((size.y - hum_img.GetBmpSize().y) / 2));
            dc.DrawBitmap(hum_img.bmp(), pot);
            pot.x = pot.x + hum_img.GetBmpSize().x;
        }
        else if (m_amsinfo.humidity_raw != -1) /*image with no number + percentage*/
        {
            // hum image
            ScalableBitmap hum_img;
            if (!wxGetApp().dark_mode()) {
                hum_img = ams_humidity_no_num_imgs[humidity_display_idx - 1];
            } else {
                hum_img = ams_humidity_no_num_dark_imgs[humidity_display_idx - 1];
            }

            pot = wxPoint(FromDIP(5), ((size.y - hum_img.GetBmpSize().y) / 2));
            dc.DrawBitmap(hum_img.bmp(), pot);
            pot.x += hum_img.GetBmpSize().x + FromDIP(3);

            // percentage
            wxString hum_percentage(std::to_string(m_amsinfo.humidity_raw));
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            dc.SetFont(Label::Body_14);
            dc.SetTextForeground(StateColor::darkModeColorFor(AMS_CONTROL_BLACK_COLOUR));

            WxFontUtils::get_suitable_font_size(0.7 * size.GetHeight(), dc);
            auto tsize1 = dc.GetMultiLineTextExtent(hum_percentage);
            pot.y = (size.y - tsize1.y) / 2;
            dc.DrawText(hum_percentage, pot);
            pot.x += (tsize1.x + FromDIP(3));

            // percentage sign
            dc.SetFont(Label::Body_12);
            WxFontUtils::get_suitable_font_size(0.5 * size.GetHeight(), dc);
            auto tsize2 = dc.GetMultiLineTextExtent(_L("%"));
            pot.y = pot.y + ((tsize1.y - tsize2.y) / 2) + FromDIP(2);
            dc.DrawText(_L("%"), pot);

            pot.x += tsize2.x;
        }

        if (m_amsinfo.support_drying())
        {
            pot.x += FromDIP(2);// spacing

            // vertical line
            dc.SetPen(wxPen(wxColour(194, 194, 194)));
            dc.SetBrush(wxBrush(wxColour(194, 194, 194)));
            dc.DrawLine(pot.x, GetSize().y / 2 - FromDIP(10), pot.x, GetSize().y / 2 + FromDIP(10));

            // sun image
            dc.SetPen(wxPen(*wxTRANSPARENT_PEN));
            pot.x += ((size.GetWidth() - pot.x) - ams_drying_img.GetBmpWidth()) / 2;// spacing
            if (m_amsinfo.is_drying) {
                pot.y = (size.y - ams_drying_img.GetBmpHeight()) / 2;
                dc.DrawBitmap(ams_drying_img.bmp(), pot);
            } else {
                pot.y = (size.y - ams_sun_img.GetBmpHeight()) / 2;
                dc.DrawBitmap(ams_sun_img.bmp(), pot);
            }
        }
    }
    else {
        //to do ...
    }
}

void AMSHumidity::msw_rescale() {
    for (auto& img : ams_humidity_imgs) { img.msw_rescale();}
    for (auto& img : ams_humidity_dark_imgs) { img.msw_rescale(); }
    for (auto &img : ams_humidity_no_num_imgs) { img.msw_rescale(); }
    for (auto &img : ams_humidity_no_num_dark_imgs) { img.msw_rescale(); }
    ams_sun_img.msw_rescale();
    ams_drying_img.msw_rescale();

    Layout();
    Refresh();
}


/*************************************************
Description:AmsItem
**************************************************/
AmsItem::AmsItem(wxWindow *parent,AMSinfo info,  AMSModel model, AMSPanelPos pos, const wxString& header)
{
    m_bitmap_extra_framework = ScalableBitmap(this, "ams_extra_framework_mid_new", 134);

    SetDoubleBuffered(true);
    m_ams_model = model;
    m_info      = info;
    m_panel_pos = pos;
    m_header_text = header;
    m_header_h = header.empty() ? 0 : FromDIP(32);

    if (m_ams_model == AMSModel::GENERIC_AMS || m_ams_model == AMSModel::N3F_AMS){
        const int lane_count = static_cast<int>(m_info.cans.size());
        const int visible_lanes = pos == AMSPanelPos::SINGLE_PANEL ? 12 : 4;
        const bool generic_layout = use_generic_ams_layout(m_ams_model);
        const int width = generic_layout && lane_count <= visible_lanes
            ? generic_ams_layout_width(this, lane_count)
            : FromDIP(264);
        const wxSize generic_size(width, FromDIP(174) + m_header_h);
        wxWindow::Create(parent, wxID_ANY, wxDefaultPosition, generic_size);
        SetSize(generic_size);
        SetMinSize(generic_size);
        // For large lane counts the card is a viewport, not the lane strip. Let
        // its parent allocate the available width; the scrolled child retains
        // the wider virtual content size.
        if (!(generic_layout && lane_count > visible_lanes))
            SetMaxSize(generic_size);
    }
    else if (is_rack_ams_model(m_ams_model)){
        const wxSize rack_size(AMS_RACK_CANS_WINDOW_SIZE.x, AMS_RACK_CANS_WINDOW_SIZE.y + m_header_h);
        wxWindow::Create(parent, wxID_ANY, wxDefaultPosition, rack_size);
        SetSize(rack_size);
        SetMinSize(rack_size);
        SetMaxSize(rack_size);
    }
    else{
        const int single_width = m_header_text.empty() ? AMS_SINGLE_CAN_SIZE.x : FromDIP(136);
        const wxSize single_size(single_width, AMS_SINGLE_CAN_SIZE.y + m_header_h);
        wxWindow::Create(parent, wxID_ANY, wxDefaultPosition, single_size);
        SetSize(single_size);
        SetMinSize(single_size);
        SetMaxSize(single_size);
    }

    create(parent);

    if (m_header_h > 0) {
        const int lane_count = m_info.lane_count > 0 ? m_info.lane_count : static_cast<int>(m_info.cans.size());
        m_header_icon = ScalableBitmap(this, lane_count <= 1 ? "ams_single_badge" : "ams_unit_badge", 28);
    }

    SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));
    Bind(wxEVT_PAINT, &AmsItem::paintEvent, this);
}

AmsItem::~AmsItem()
{
}

void AmsItem::create(wxWindow *parent)
{
    Freeze();
    if (is_rack_ams_model(m_ams_model)) {
        // Rack AMS (H3C AMS-3H / AMS-3P): all slots in two staggered rows (see rack_ams_slot_rows).
        // canindex and the RFID refresh index are the slot id, so selection and load/unload keep using it.
        sizer_item = new wxBoxSizer(wxVERTICAL);
        sizer_can  = new wxBoxSizer(wxVERTICAL);
        if (m_header_h > 0)
            sizer_item->AddSpacer(m_header_h);
        for (const auto &row : rack_ams_slot_rows(m_info.cans.size())) {
            auto row_sizer = new wxBoxSizer(wxHORIZONTAL);
            for (int slot : row) {
                m_can_count = slot;
                AddCan(m_info.cans[slot], slot, m_info.cans.size(), row_sizer);
            }
            sizer_can->Add(row_sizer, 0, wxALIGN_CENTER_HORIZONTAL, 0);
        }
        m_can_count = m_info.cans.size();

        m_humidity = new AMSHumidity(this, wxID_ANY, m_info);
        m_panel_road = new AMSRoadUpPart(this, wxID_ANY, m_info, m_ams_model);
        sizer_item->Add(sizer_can, 0, wxALIGN_CENTER_HORIZONTAL, 0);
        sizer_item->Add(m_humidity, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP(2));
        sizer_item->Add(m_panel_road, 1, wxEXPAND);
        SetSizer(sizer_item);
    }
    //if (m_ams_model == AMSModel::GENERIC_AMS)
    else if (m_ams_model != AMSModel::AMS_LITE) {
        sizer_can = new wxBoxSizer(wxHORIZONTAL);
        sizer_item = new wxBoxSizer(wxVERTICAL);
        if (m_header_h > 0)
            sizer_item->AddSpacer(m_header_h);
        const bool generic_layout = use_generic_ams_layout(m_ams_model);
        const int lane_count = static_cast<int>(m_info.cans.size());
        const int content_width = generic_layout ? generic_ams_layout_width(this, lane_count) : 0;
        const bool scroll_lanes = generic_layout && lane_count > (m_panel_pos == AMSPanelPos::SINGLE_PANEL ? 12 : 4);
        const auto lane_centers = generic_layout
            ? generic_ams_lane_centers(lane_count, content_width)
            : std::vector<int>();

        m_can_parent = this;
        if (scroll_lanes) {
            m_can_scroll = new wxScrolledWindow(this, wxID_ANY);
            m_can_scroll->SetScrollRate(FromDIP(10), 0);
            m_can_scroll->SetMinSize(wxSize(FromDIP(264), FromDIP(143)));
            m_can_scroll->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));
            m_can_scroll_sizer = new wxBoxSizer(wxVERTICAL);
            m_can_scroll->SetSizer(m_can_scroll_sizer);
            m_can_parent = m_can_scroll;
        }

        int previous_right = 0;
        for (int can_index = 0; can_index < lane_count; ++can_index) {
            if (generic_layout) {
                const int left = lane_centers[can_index] - FromDIP(26);
                sizer_can->AddSpacer(std::max(0, left - previous_right));
                AddCan(m_info.cans[can_index], m_can_count, m_info.cans.size(), sizer_can);
                previous_right = left + FromDIP(52);
            }
            else {
                AddCan(m_info.cans[can_index], m_can_count, m_info.cans.size(), sizer_can);
            }
            m_can_count++;
        }
        if (generic_layout)
            sizer_can->AddSpacer(std::max(0, content_width - previous_right));
        if (generic_layout)
            sizer_can->SetMinSize(wxSize(content_width, -1));

        //auto        road_panel = new wxWindow(this, wxID_ANY);
        //auto        road_panel = new wxPanel(this, wxID_ANY);
        //road_panel->SetSize(AMS_CAN_ROAD_SIZE);
        //road_panel->SetMinSize(AMS_CAN_ROAD_SIZE);
        if (m_ams_model == AMSModel::GENERIC_AMS || m_ams_model == AMSModel::N3F_AMS || m_ams_model == AMSModel::N3S_AMS){
            m_humidity = new AMSHumidity(this, wxID_ANY, m_info);
            sizer_item->Add(m_humidity, 0, wxALIGN_CENTER_HORIZONTAL, 0);
        }
        else{
            if (m_ams_model == EXT_AMS){
                m_ext_image = new AMSExtImage(this, m_panel_pos, 1, true);
                const wxSize ext_image_size(FromDIP(52), FromDIP(30));
                m_ext_image->SetMinSize(ext_image_size);
                m_ext_image->SetMaxSize(ext_image_size);
                m_ext_image->SetSize(ext_image_size);
                sizer_item->Add(m_ext_image, 0, wxALIGN_CENTER | wxTOP, FromDIP(2));
            }
        }
        m_panel_road = new AMSRoadUpPart(m_can_parent, wxID_ANY, m_info, m_ams_model);

        if (scroll_lanes) {
            m_can_scroll_sizer->Add(sizer_can, 0, wxALIGN_LEFT, 0);
            m_can_scroll_sizer->Add(m_panel_road, 0, wxALIGN_LEFT, 0);
            sizer_item->Add(m_can_scroll, 1, wxEXPAND);
        }
        else {
            sizer_item->Add(sizer_can, 0, wxALIGN_CENTER_HORIZONTAL, 0);
            //sizer_item->Add(m_panel_road, 0, wxALIGN_CENTER_HORIZONTAL, 0);
            sizer_item->Add(m_panel_road, 1, wxEXPAND);
        }

        SetSizer(sizer_item);
    }
    else{
        sizer_can_extra = new wxGridSizer(2, 2, FromDIP(18), FromDIP(20));
        //sizer_can_extra = new wxGridSizer(2, 2, 20, 20);
        sizer_item = new wxBoxSizer(wxVERTICAL);
        if (m_header_h > 0)
            sizer_item->AddSpacer(m_header_h);
        if (m_info.cans.size() == GENERIC_AMS_SLOT_NUM){
            // The U1's agent reports its four toolheads as an AMS Lite, whose grid is the A1's
            // (1 4 / 2 3). Draw the U1 as its toolheads sit, 1 3 / 2 4.
            const PresetBundle* bundle = wxGetApp().preset_bundle;
            if (bundle && bundle->printers.get_edited_preset().config.opt_string("printer_model") == "Snapmaker U1")
                m_lite_can_order = { { 0, 2, 1, 3 } };
            for (size_t pos = 0; pos < m_lite_can_order.size(); ++pos)
                AddLiteCan(m_info.cans[m_lite_can_order[pos]], m_lite_can_order[pos], pos < 2, sizer_can_extra);
            m_can_count = GENERIC_AMS_SLOT_NUM;
        }

        sizer_item->Add(sizer_can_extra, 0, wxALIGN_CENTER_HORIZONTAL | wxALIGN_TOP, 0);
        //sizer_item->Add(sizer_can_extra, 0, wxALIGN_CENTER);
        SetSizer(sizer_item);
    }


    apply_lane_states();
    Layout();
    Fit();
    if (m_can_scroll) {
        m_can_scroll->Layout();
        m_can_scroll->FitInside();
    }
    Thaw();
    //Refresh();
}

void AmsItem::AddCan(Caninfo caninfo, int canindex, int maxcan, wxBoxSizer* sizer)
{
    auto        amscan = new wxWindow(m_can_parent ? m_can_parent : this, wxID_ANY);

    amscan->SetSize(wxSize(FromDIP(52), FromDIP(109)));
    amscan->SetMinSize(wxSize(FromDIP(52), FromDIP(109)));

    amscan->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));
    //amscan->SetBackgroundColour(wxTRANSPARENT);

    wxBoxSizer* m_sizer_ams = new wxBoxSizer(wxVERTICAL);

    AMSrefresh* m_panel_refresh;
    if (m_ams_model != AMSModel::EXT_AMS)
    {
        m_panel_refresh = new AMSrefresh(amscan, m_info.ams_id, wxString::FromUTF8(caninfo.can_id), caninfo);
        m_can_refresh_list[caninfo.can_id] = m_panel_refresh;
    }
    else if (m_ams_model == AMSModel::EXT_AMS){
        m_ext_text = new AMSExtText(amscan, wxID_ANY);
    }

    AMSLib* m_panel_lib = nullptr;
    if (m_ams_model == AMSModel::EXT_AMS && m_info.ext_type == AMSModelOriginType::LITE_EXT) {
        m_panel_lib = new AMSLib(amscan, m_info.ams_id, caninfo, AMSModelOriginType::LITE_EXT);
    }
    else{
        m_panel_lib = new AMSLib(amscan, m_info.ams_id, caninfo);
    }

    try{
        m_panel_lib->Bind(wxEVT_LEFT_DOWN, [this, canindex](wxMouseEvent& ev) {
            if (!wxWindow::IsEnabled()) { ev.Skip(); return; }
            m_canlib_selection = canindex;
            // m_canlib_id        = caninfo.can_id;

            for (auto lib_it : m_can_lib_list) {
                AMSLib* lib = lib_it.second;
                if (lib->m_can_index == m_canlib_selection) {
                    wxCommandEvent evt(EVT_AMS_UNSELETED_VAMS);
                    evt.SetString(m_info.ams_id);
                    wxPostEvent(GetParent()->GetParent(), evt);
                    lib->OnSelected();
                }
                else {
                    lib->UnSelected();
                }
            }
            ev.Skip();
            });

        m_panel_lib->m_ams_model = m_ams_model;
        m_panel_lib->m_ams_id = m_info.ams_id;
        m_panel_lib->m_slot_id = caninfo.can_id;
        m_panel_lib->m_info.can_id = caninfo.can_id;
        m_panel_lib->m_can_index = canindex;
    }
    catch (...)
    {
        ;
    }

    //auto m_panel_road = new AMSRoad(amscan, wxID_ANY, caninfo, canindex, maxcan, wxDefaultPosition, AMS_CAN_ROAD_SIZE);

    if (m_ams_model != AMSModel::AMS_LITE && m_ams_model != AMSModel::EXT_AMS) {
        m_sizer_ams->Add(0, 0, 0, wxALIGN_CENTER_HORIZONTAL, 0);
        m_sizer_ams->Add(m_panel_refresh, 0, wxALIGN_CENTER_HORIZONTAL | wxDOWN, FromDIP(4));
        m_sizer_ams->Add(m_panel_lib, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    }
    else
    {
        if (m_ams_model == AMSModel::EXT_AMS){
            m_sizer_ams->Add(0, 0, 0, wxALIGN_CENTER_HORIZONTAL, 0);
            //m_sizer_ams->Add(m_panel_text, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, 4);
            m_sizer_ams->Add(m_ext_text, 0, wxALIGN_CENTER_HORIZONTAL | wxDOWN, 0);
            m_sizer_ams->Add(m_panel_lib, 0, wxALIGN_CENTER_HORIZONTAL, 0);
        }
    }


    amscan->SetSizer(m_sizer_ams);
    amscan->Layout();
    amscan->Fit();

    if (is_rack_ams_model(m_ams_model)) {
        // rack AMS rows: no side margins so a 5-slot row fits the 264 px panel; draw and hit-test the can
        // like a 4-slot AMS can (AMSLib has no rack-specific rendering)
        m_panel_lib->m_ams_model = AMSModel::GENERIC_AMS;
        sizer->Add(amscan, 0, wxTOP, FromDIP(2));
    } else {
        const int margin = use_generic_ams_layout(m_ams_model) ? 0 : FromDIP(5);
        sizer->Add(amscan, 0, wxUP | wxLEFT | wxRIGHT, margin);
    }

    m_can_lib_list[caninfo.can_id] = m_panel_lib;
    //m_can_road_list[caninfo.can_id] = m_panel_road;
}

void AmsItem::AddLiteCan(Caninfo caninfo, int canindex, bool top_row, wxGridSizer* sizer)
{
    auto        amscan = new wxWindow(this, wxID_ANY);
    /*amscan->SetSize(wxSize(FromDIP(49), FromDIP(72)));
    amscan->SetMinSize(wxSize(FromDIP(49), FromDIP(72)));
    amscan->SetMaxSize(wxSize(FromDIP(49), FromDIP(72)));*/
    amscan->SetSize(wxSize(FromDIP(80), FromDIP(72)));
    amscan->SetMinSize(wxSize(FromDIP(80), FromDIP(72)));
    amscan->SetMaxSize(wxSize(FromDIP(80), FromDIP(72)));

    amscan->SetBackgroundColour(StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR));

    wxBoxSizer* m_sizer_ams = new wxBoxSizer(wxHORIZONTAL);

    auto m_panel_lib = new AMSLib(amscan, m_info.ams_id, caninfo);

    m_panel_lib->Bind(wxEVT_LEFT_DOWN, [this, canindex](wxMouseEvent& ev) {
        if (!wxWindow::IsEnabled()) { ev.Skip(); return; }
        m_canlib_selection = canindex;
        // m_canlib_id        = caninfo.can_id;

        for (auto lib_it : m_can_lib_list) {
            AMSLib* lib = lib_it.second;
            if (lib->m_can_index == m_canlib_selection) {
                wxCommandEvent evt(EVT_AMS_UNSELETED_VAMS);
                evt.SetString(m_info.ams_id);
                wxPostEvent(GetParent()->GetParent(), evt);
                lib->OnSelected();
            }
            else {
                lib->UnSelected();
            }
        }
        ev.Skip();
        });

    auto ams_refresh = new AMSrefresh(amscan, m_info.ams_id, canindex, caninfo);
    m_can_refresh_list[caninfo.can_id] = ams_refresh;
    m_panel_lib->m_ams_model = m_ams_model;
    m_panel_lib->m_ams_id = m_info.ams_id;
    m_panel_lib->m_slot_id = caninfo.can_id;
    m_panel_lib->m_info.can_id = caninfo.can_id;
    m_panel_lib->m_can_index = canindex;
    m_panel_lib->m_lite_top_row = top_row;

    //auto m_panel_road = new AMSRoad(amscan, wxID_ANY, caninfo, canindex, maxcan, wxDefaultPosition, AMS_CAN_ROAD_SIZE);
    if (caninfo.can_id == "0" || caninfo.can_id == "1") {
        m_sizer_ams->Add(ams_refresh, 0, wxALIGN_LEFT | wxALIGN_CENTER_VERTICAL, 0);
    }
    // Cans 0 and 1 form the left column; each can sits against the road between the two rows
    m_sizer_ams->Add(m_panel_lib, 0, (canindex <= 1 ? wxALIGN_RIGHT : wxALIGN_LEFT) | (top_row ? wxALIGN_BOTTOM : wxALIGN_TOP), 0);
    if (caninfo.can_id == "2" || caninfo.can_id == "3") {
        m_sizer_ams->Add(ams_refresh, 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL, 0);
    }
    amscan->SetSizer(m_sizer_ams);
    amscan->Layout();
    amscan->Fit();

    sizer->Add(amscan, 0, wxUP | wxLEFT | wxRIGHT, FromDIP(5));

    m_can_lib_list[caninfo.can_id] = m_panel_lib;
    //m_can_road_list[caninfo.can_id] = m_panel_road;
}

wxString tool_reach_text(const std::vector<int>& tools, const char* separator)
{
    if (tools.empty())
        return {};
    std::vector<int> sorted = tools;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    wxString out;
    for (std::size_t i = 0; i < sorted.size();) {
        std::size_t j = i + 1;
        while (j < sorted.size() && sorted[j] == sorted[j - 1] + 1)
            ++j;
        if (!out.empty())
            out += separator;
        out += MachineObject::tool_display_name(sorted[i]);
        if (j - i > 1)
            out += "–" + MachineObject::tool_display_name(sorted[j - 1]);
        i = j;
    }
    return out;
}

void AmsItem::apply_lane_states()
{
    const bool shared = m_info.is_shared();
    for (auto& [can_id, lib] : m_can_lib_list) {
        if (!lib)
            continue;
        const int pos = m_info.can_position(can_id);
        const Caninfo* can = pos >= 0 ? &m_info.cans[static_cast<size_t>(pos)] : &lib->m_info;
        int slot = -1;
        try { slot = std::stoi(can->can_id); } catch (...) {}
        const int nozzle = m_info.lane_nozzle(slot);
        std::string tag;
        if (shared) {
            tag = std::string(tool_reach_text(m_info.can_tools(*can), ",").ToUTF8());
        } else if (nozzle >= 0) {
            // TRN %d is a hotend's position number on its toolhead, e.g. H1.
            tag = std::string(wxString::Format(_L("H%d"), nozzle + 1).ToUTF8());
        }
        lib->set_reach_tag(tag);
    }
}

void AmsItem::UpdateInfo(AMSinfo info)
{
    if (m_info == info)
    {
        apply_lane_states();
        return;
    }

    m_info      = info;
    m_can_count = info.cans.size();

    if (m_humidity)
    {
        m_humidity->UpdateInfo(m_info);
    }

    // Each drawn slot takes the information of the slot with its id.
    for (const Caninfo& can : info.cans) {
        auto it = m_can_refresh_list.find(can.can_id);
        if (it == m_can_refresh_list.end()) break;

        auto refresh = it->second;
        if (refresh != nullptr){
            refresh->UpdateInfo(info.ams_id, can);
            refresh->Show();
        }
    }

    for (auto& [can_id, lib] : m_can_lib_list) {
        if (lib != nullptr){
            const int position = info.can_position(can_id);
            if (position >= 0){
                lib->UpdateInfo(info.cans[position], info.ams_id);
                lib->Show();
            }
            else{
                lib->Hide();
            }
        }
    }
    if (m_panel_road != nullptr){
        m_panel_road->UpdateInfo(m_info);
    }
    apply_lane_states();

    Layout();
    if (m_can_scroll) {
        m_can_scroll->Layout();
        m_can_scroll->FitInside();
    }
}

void AmsItem::ClearSelection()
{
    m_canlib_selection = -1;
    m_canlib_id.clear();
    for (auto& lib : m_can_lib_list) {
        if (lib.second)
            lib.second->UnSelected();
    }
}

void AmsItem::SelectCan(std::string canid)
{
    bool found = false;
    for (auto lib_it : m_can_lib_list) {
        AMSLib* lib = lib_it.second;
        if (lib && lib->m_info.can_id == canid) {
            m_canlib_selection = lib->m_can_index;
            found = true;
            break;
        }
    }
    if (!found) {
        ClearSelection();
        return;
    }

    m_canlib_id = canid;

    for (auto lib_it : m_can_lib_list) {
        AMSLib* lib = lib_it.second;
        if (lib && lib->m_info.can_id == m_canlib_id) {
            wxCommandEvent evt(EVT_AMS_UNSELETED_VAMS);
            evt.SetString(m_info.ams_id);
            wxPostEvent(GetParent()->GetParent(), evt);
            lib->OnSelected();
        } else if (lib) {
            lib->UnSelected();
        }
    }
}

wxColour AmsItem::GetTagColr(wxString canid)
{
    auto tag_colour = *wxWHITE;
    for (auto lib_it : m_can_lib_list) {
        AMSLib* lib = lib_it.second;
        if (canid == lib->m_info.can_id) tag_colour = lib->GetLibColour();
    }
    return tag_colour;
}

void AmsItem::SetAmsStepExtra(wxString canid, AMSPassRoadType type, AMSPassRoadSTEP step)
{
    if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_COMBO_LOAD_STEP1 || step == AMSPassRoadSTEP::AMS_ROAD_STEP_1) {
        SetAmsStep(canid.ToStdString());
    }else if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_COMBO_LOAD_STEP2 || step == AMSPassRoadSTEP::AMS_ROAD_STEP_2) {
        SetAmsStep(canid.ToStdString());
    }else if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_COMBO_LOAD_STEP3 || step == AMSPassRoadSTEP::AMS_ROAD_STEP_3) {
        SetAmsStep(canid.ToStdString());
    }else if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_NONE) {
        SetAmsStep("");
    }
}

void AmsItem::SetAmsStep(std::string amsid, std::string canid, AMSPassRoadType type, AMSPassRoadSTEP step)
{
    if (m_panel_road){
        m_panel_road->UpdatePassRoad(amsid, canid, type, step);
    }
    if (m_info.ams_id != amsid){
        return;
    }

    SetAmsStepExtra(canid, type, step);
    /*if (m_info.ams_type == AMSModel::EXTRA_AMS){
        SetAmsStepExtra(canid, type, step);
    }*/

    /*if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_NONE){
        m_road_canid = "";
    }
    else{
        m_road_canid = canid;
    }*/

}

//void AmsItem::SetAmsStep(wxString amsid, wxString canid, AMSPassRoadType type, AMSPassRoadSTEP step)
//{
//
//    if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_NONE) {
//        for (auto road_it : m_can_road_list) {
//            AMSRoad* road = road_it.second;
//            auto      pr   = std::vector<AMSPassRoadMode>{};
//            pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_NONE);
//            road->OnPassRoad(pr);
//        }
//
//        return;
//    }
//
//
//    auto tag_can_index = -1;
//    for (auto road_it : m_can_road_list) {
//        AMSRoad* road = road_it.second;
//        if (canid == road->m_info.can_id) { tag_can_index = road->m_canindex; }
//    }
//    if (tag_can_index == -1) return;
//
//    // get colour
//    auto tag_colour = *wxWHITE;
//    for (auto lib_it : m_can_lib_list) {
//        AMSLib* lib = lib_it.second;
//        if (canid == lib->m_info.can_id) tag_colour = lib->GetLibColour();
//    }
//
//    // unload
//    if (type == AMSPassRoadType::AMS_ROAD_TYPE_UNLOAD) {
//        for (auto road_it : m_can_road_list) {
//            AMSRoad* road = road_it.second;
//
//            auto index = road->m_canindex;
//            auto pr    = std::vector<AMSPassRoadMode>{};
//
//            pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_BOTTOM);
//            if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_2) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_BOTTOM); }
//
//            if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_3) {
//                if (index == tag_can_index && index > 0) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_LEFT); }
//                if (index < tag_can_index && index > 0) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_LEFT_RIGHT); }
//                if (index == 0 && tag_can_index == index) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_TOP); }
//                if (index == 0 && tag_can_index > index) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_RIGHT); }
//            }
//
//            road->SetPassRoadColour(tag_colour);
//            road->OnPassRoad(pr);
//        }
//    }
//
//    // load
//    if (type == AMSPassRoadType::AMS_ROAD_TYPE_LOAD) {
//        for (auto road_it : m_can_road_list) {
//            AMSRoad* road = road_it.second;
//
//            auto index = road->m_canindex;
//            auto pr    = std::vector<AMSPassRoadMode>{};
//
//            if (index == tag_can_index && index > 0) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_LEFT); }
//            if (index < tag_can_index && index > 0) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_LEFT_RIGHT); }
//            if (index == 0 && tag_can_index == index) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_TOP); }
//            if (index == 0 && tag_can_index > index) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_RIGHT); }
//
//            if (step == AMSPassRoadSTEP::AMS_ROAD_STEP_2) { pr.push_back(AMSPassRoadMode::AMS_ROAD_MODE_END_BOTTOM); }
//
//            road->SetPassRoadColour(tag_colour);
//            road->OnPassRoad(pr);
//        }
//    }
//}

void AmsItem::SetAmsStep(std::string can_id)
{
    if (m_road_canid != can_id) {
        m_road_canid = can_id;
        Refresh();
    }
    for (auto lib : m_can_lib_list){
        if (lib.second->m_info.can_id == can_id){
            lib.second->on_pass_road(true);
        }
        else{
            lib.second->on_pass_road(false);
        }
    }
}

void AmsItem::PlayRridLoading(wxString canid)
{
    for (auto refresh_it : m_can_refresh_list) {
        AMSrefresh* refresh = refresh_it.second;
        if (refresh->GetCanId() == canid) { refresh->PlayLoading(); }
    }
}

std::string AmsItem::GetCurrentCan()
{
    if (m_canlib_selection < 0)
        return "";

    // The selected slot's id, which is not its drawn position on a unit that lists only some slots.
    const std::string can_id = m_info.can_id_at(m_canlib_selection);
    return !can_id.empty() ? can_id : wxString::Format("%d", m_canlib_selection).ToStdString();
}

void AmsItem::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void AmsItem::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void AmsItem::doRender(wxDC& dc)
{
    wxSize     size = GetSize();
    const bool dark = wxGetApp().dark_mode();
    const int radius = FromDIP(10);
    const wxColour body = StateColor::darkModeColorFor(AMS_CONTROL_DEF_LIB_BK_COLOUR);
    const wxColour panel = StateColor::darkModeColorFor(AMS_CONTROL_DEF_BLOCK_BK_COLOUR);
    const wxColour edge = dark ? wxColour(86, 86, 98) : wxColour(214, 220, 228);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(panel));
    dc.DrawRectangle(0, 0, size.x, size.y);
    dc.SetPen(wxPen(edge, 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(body));
    dc.DrawRoundedRectangle(0, 0, size.x, size.y, radius);

    if (!m_header_text.empty()) {
        int text_x = FromDIP(8);
        if (m_header_icon.bmp().IsOk()) {
            const wxSize icon_size = m_header_icon.GetBmpSize();
            dc.DrawBitmap(m_header_icon.bmp(), text_x, std::max(0, (m_header_h - icon_size.y) / 2), true);
            text_x += icon_size.x + FromDIP(6);
        }
        dc.SetFont(Label::Body_12);
        dc.SetTextForeground(dark ? wxColour(232, 234, 239) : AMS_CONTROL_GRAY800);
        const wxString shown = wxControl::Ellipsize(m_header_text, dc, wxELLIPSIZE_END, std::max(0, size.x - text_x - FromDIP(10)));
        const wxSize ts = dc.GetTextExtent(shown);
        dc.DrawText(shown, text_x, std::max(0, (m_header_h - ts.y) / 2));
    }

    //road for extra
    if (m_ams_model == AMSModel::AMS_LITE) {
        dc.DrawBitmap(m_bitmap_extra_framework.bmp(), (size.x - m_bitmap_extra_framework.GetBmpSize().x) / 2, (size.y - m_bitmap_extra_framework.GetBmpSize().y) / 2 - FromDIP(4));

        // A1
        dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 2, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
        RenderLiteRoad(dc, size);
    }
}

// Orca: toggle the road segment below the item (m_panel_road). Used to drop the external-spool
// road when a Filament Track Switch is installed. No-op (returns false) when already in state.
bool AmsItem::ShowRoad(bool show)
{
    if (!m_panel_road) return false;
    if (m_panel_road->IsShown() == show) return false;
    m_panel_road->Show(show);
    Layout();
    Refresh();
    return true;
}

void AmsItem::SetExternalRoadStyle(const wxColour& colour, bool dotted)
{
    if (m_panel_road)
        m_panel_road->SetExternalStyle(colour, dotted);
}

void AmsItem::RenderLiteRoad(wxDC& dc, wxSize size) {
    auto end_top = size.x - FromDIP(3);
    if (m_panel_pos == AMSPanelPos::RIGHT_PANEL){
        end_top = 0;
    }
    auto passroad_width = 4;
    auto a1_top = m_panel_pos == AMSPanelPos::RIGHT_PANEL ? size.y / 2 - FromDIP(4) : size.y / 2;
    auto a2_top = m_panel_pos == AMSPanelPos::RIGHT_PANEL ? size.y / 2 : size.y / 2 - FromDIP(4);
    auto a3_top = m_panel_pos == AMSPanelPos::RIGHT_PANEL ? size.y / 2 + FromDIP(8) : size.y / 2 + FromDIP(4);
    auto a4_top = m_panel_pos == AMSPanelPos::RIGHT_PANEL ? size.y / 2 + FromDIP(4) : size.y / 2 + FromDIP(8);

    if (m_can_lib_list.empty()) {
        //to Extruder
        dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 2, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
        auto top = std::min(a1_top, a2_top);
        dc.DrawLine(end_top, top, end_top, size.y);
        return;
    }

    try
    {
        // Can ids by grid position, see m_lite_can_order
        const std::string tl = std::to_string(m_lite_can_order[0]), tr = std::to_string(m_lite_can_order[1]),
                          bl = std::to_string(m_lite_can_order[2]), br = std::to_string(m_lite_can_order[3]);
        auto a1_left = m_can_lib_list[tl]->GetScreenPosition().x + m_can_lib_list[tl]->GetSize().x / 2;
        auto local_pos1 = GetScreenPosition().x + GetSize().x / 2;
        a1_left = size.x / 2 + (a1_left - local_pos1);
        dc.DrawLine(a1_left, FromDIP(30), a1_left, a1_top);
        dc.DrawLine(a1_left, a1_top, end_top, a1_top);

        // A2
        auto a2_left = m_can_lib_list[tr]->GetScreenPosition().x + m_can_lib_list[tr]->GetSize().x / 2;
        auto local_pos2 = GetScreenPosition().x + GetSize().x / 2;
        a2_left = size.x / 2 + (a2_left - local_pos2);
        dc.DrawLine(a2_left, FromDIP(30), a2_left, a2_top);
        dc.DrawLine(a2_left, a2_top, end_top, a2_top);

        // A3
        auto a3_left = m_can_lib_list[bl]->GetScreenPosition().x + m_can_lib_list[bl]->GetSize().x / 2;
        auto local_pos3 = GetScreenPosition().x + GetSize().x / 2;
        a3_left = size.x / 2 + (a3_left - local_pos3);
        dc.DrawLine(a3_left, FromDIP(160), a3_left, a3_top);
        dc.DrawLine(a3_left, a3_top, end_top, a3_top);


        //// A4
        auto a4_left = m_can_lib_list[br]->GetScreenPosition().x + m_can_lib_list[br]->GetSize().x / 2;
        auto local_pos4 = GetScreenPosition().x + GetSize().x / 2;
        a4_left = size.x / 2 + (a4_left - local_pos4);
        dc.DrawLine(a4_left, FromDIP(160), a4_left, a4_top);
        dc.DrawLine(a4_left, a4_top, end_top, a4_top);

        //to Extruder
        dc.SetPen(wxPen(AMS_CONTROL_GRAY500, 2, wxPENSTYLE_SOLID));
        dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
        auto top = std::min(a1_top, a2_top);
        dc.DrawLine(end_top, top, end_top, size.y);


        if (!m_road_canid.empty()) {
            int can_idx = atoi(m_road_canid.c_str());
            if (can_idx < 0 || can_idx >= m_info.cans.size()) {
                return;
            }
            m_road_colour = m_info.cans[can_idx].material_colour;
            dc.SetPen(wxPen(m_road_colour, passroad_width, wxPENSTYLE_SOLID));
            if (m_road_canid == tl) {
                dc.DrawLine(a1_left, FromDIP(30), a1_left, a1_top);
                dc.DrawLine(a1_left, a1_top, end_top, a1_top);
                dc.DrawLine(end_top, a1_top, end_top, size.y);
            }

            if (m_road_canid == tr) {
                dc.DrawLine(a2_left, FromDIP(30), a2_left, a2_top);
                dc.DrawLine(a2_left, a2_top, end_top, a2_top);
                dc.DrawLine(end_top, a2_top, end_top, size.y);
            }

            if (m_road_canid == bl) {
                dc.DrawLine(a3_left, FromDIP(160), a3_left, a3_top);
                dc.DrawLine(a3_left, a3_top, end_top, a3_top);
                dc.DrawLine(end_top, a3_top, end_top, size.y);
            }

            if (m_road_canid == br) {
                dc.DrawLine(a4_left, FromDIP(160), a4_left, a4_top);
                dc.DrawLine(a4_left, a4_top, end_top, a4_top);
                dc.DrawLine(end_top, a4_top, end_top, size.y);
            }
        }
    }
    catch (...) {}
}

void AmsItem::StopRridLoading(wxString canid)
{
    for (auto refresh_it : m_can_refresh_list) {
        AMSrefresh* refresh = refresh_it.second;
        if (refresh->GetCanId() == canid) { refresh->StopLoading(); }
    }
}

void AmsItem::msw_rescale()
{
    for (auto refresh_it : m_can_refresh_list) {
        AMSrefresh* refresh = refresh_it.second;
        if(refresh) refresh->msw_rescale();
    }

    for (auto lib_it : m_can_lib_list) {
        AMSLib* lib = lib_it.second;
        if (lib) lib->msw_rescale();
    }
    if (m_humidity != nullptr) m_humidity->msw_rescale();
    if (m_ext_text != nullptr) m_ext_text->msw_rescale();
    if (m_ext_image != nullptr) m_ext_image->msw_rescale(); //ext image upon the lib

    m_bitmap_extra_framework = ScalableBitmap(this, "ams_extra_framework_mid_new", 134);
    if (m_header_icon.bmp().IsOk())
        m_header_icon.msw_rescale();

    Layout();
    Refresh();
}

void AmsItem::show_sn_value(bool show)
{
    for (auto lib_it : m_can_lib_list) {
        AMSLib* lib = lib_it.second;
        if (lib) lib->show_kn_value(show);
    }
}

DevExtruderImage::DevExtruderImage(wxWindow *parent, wxWindowID id, int extruder_num, const wxPoint &pos, const wxSize &size) : wxWindow(parent, id, pos, wxDefaultSize), m_extruder_num(extruder_num)
{
    // wxWindow::Create(parent, id, pos, wxSize(FromDIP(45), FromDIP(112)));
    SetBackgroundColour(*wxWHITE);
    SetSize(wxSize(FromDIP(48), FromDIP(112)));
    SetMinSize(wxSize(FromDIP(48), FromDIP(112)));
    SetMaxSize(wxSize(FromDIP(48), FromDIP(112)));


    m_left_extruder_active_filled    = new ScalableBitmap(this, "left_extruder_active_filled", 62);
    m_left_extruder_active_empty     = new ScalableBitmap(this, "left_extruder_active_empty", 62);
    m_left_extruder_unactive_filled  = new ScalableBitmap(this, "left_extruder_unactive_filled", 62);
    m_left_extruder_unactive_empty   = new ScalableBitmap(this, "left_extruder_unactive_empty", 62);
    m_right_extruder_active_filled   = new ScalableBitmap(this, "right_extruder_active_filled", 62);
    m_right_extruder_active_empty    = new ScalableBitmap(this, "right_extruder_active_empty", 62);
    m_right_extruder_unactive_filled = new ScalableBitmap(this, "right_extruder_unactive_filled", 62);
    m_right_extruder_unactive_empty  = new ScalableBitmap(this, "right_extruder_unactive_empty", 62);

    m_extruder_single_nozzle_empty_load    = new ScalableBitmap(this, "monitor_extruder_empty_load", 106);
    m_extruder_single_nozzle_empty_unload  = new ScalableBitmap(this, "monitor_extruder_empty_unload", 106);
    m_extruder_single_nozzle_filled_load   = new ScalableBitmap(this, "monitor_extruder_filled_load", 106);
    m_extruder_single_nozzle_filled_unload = new ScalableBitmap(this, "monitor_extruder_filled_unload", 106);

    Bind(wxEVT_PAINT, &DevExtruderImage::paintEvent, this);
}

void DevExtruderImage::msw_rescale()
{
    m_left_extruder_active_filled->msw_rescale();
    m_left_extruder_active_empty->msw_rescale();
    m_left_extruder_unactive_filled->msw_rescale();
    m_left_extruder_unactive_empty->msw_rescale();
    m_right_extruder_active_filled->msw_rescale();
    m_right_extruder_active_empty->msw_rescale();
    m_right_extruder_unactive_filled->msw_rescale();
    m_right_extruder_unactive_empty->msw_rescale();

    m_extruder_single_nozzle_empty_load->msw_rescale();
    m_extruder_single_nozzle_empty_unload->msw_rescale();
    m_extruder_single_nozzle_filled_load->msw_rescale();
    m_extruder_single_nozzle_filled_unload->msw_rescale();
    Layout();
    Refresh();
}

void DevExtruderImage::render(wxDC &dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({0, 0}, size, &dc, {0, 0});

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void DevExtruderImage::doRender(wxDC &dc)
{
    auto size = GetSize();
    auto pot = wxPoint(size.x / 2, (size.y - m_left_extruder_active_filled->GetBmpSize().y) / 2);

    if (m_extruder_num >= 2)
    {
        ScalableBitmap *left_extruder_bmp{nullptr};
        ScalableBitmap *right_extruder_bmp{nullptr};

        switch (m_right_ext_state)
        {
            case DevExtruderState::FILLED_LOAD:
                right_extruder_bmp = current_extruder_loc == "right" ? m_right_extruder_active_filled : m_right_extruder_unactive_filled;
                break;
            case DevExtruderState::FILLED_UNLOAD:
                right_extruder_bmp = current_extruder_loc == "right" ? m_right_extruder_active_filled : m_right_extruder_unactive_filled;
                break;
            case DevExtruderState::EMPTY_LOAD:
                if (current_extruder_loc.empty())
                {
                    right_extruder_bmp = m_right_extruder_active_empty;
                }
                else
                {
                    right_extruder_bmp = current_extruder_loc == "right" ? m_right_extruder_active_empty : m_right_extruder_unactive_empty;
                }
                break;
            case DevExtruderState::EMPTY_UNLOAD:
                right_extruder_bmp = current_extruder_loc == "right" ? m_right_extruder_active_empty : m_right_extruder_unactive_empty;
                break;
            default: break;
        }

        switch (m_left_ext_state)
        {
            case DevExtruderState::FILLED_LOAD:
                left_extruder_bmp = current_extruder_loc == "left" ? m_left_extruder_active_filled : m_left_extruder_unactive_filled;
                break;
            case DevExtruderState::FILLED_UNLOAD:
                left_extruder_bmp = current_extruder_loc == "left" ? m_left_extruder_active_filled : m_left_extruder_unactive_filled;
                break;
            case DevExtruderState::EMPTY_LOAD:
                if (current_extruder_loc.empty())
                {
                    left_extruder_bmp = m_left_extruder_active_empty;
                }
                else
                {
                    left_extruder_bmp = current_extruder_loc == "left" ? m_left_extruder_active_empty : m_left_extruder_unactive_empty;
                }
                break;
            case DevExtruderState::EMPTY_UNLOAD:
                left_extruder_bmp = current_extruder_loc == "left" ? m_left_extruder_active_empty : m_left_extruder_unactive_empty;
                break;
            default: break;
        }

        if (left_extruder_bmp) { dc.DrawBitmap(left_extruder_bmp->bmp(), pot.x - left_extruder_bmp->GetBmpWidth(), pot.y); }
        if (right_extruder_bmp) { dc.DrawBitmap(right_extruder_bmp->bmp(), pot.x, pot.y); }
    }
    else
    {
        ScalableBitmap *extruder_bmp = nullptr;
        switch (m_single_ext_state)
        {
            case DevExtruderState::FILLED_LOAD:
                extruder_bmp = m_extruder_single_nozzle_filled_load;
                break;
            case DevExtruderState::FILLED_UNLOAD:
                extruder_bmp = m_extruder_single_nozzle_filled_unload;
                break;
            case DevExtruderState::EMPTY_LOAD:
                extruder_bmp = m_extruder_single_nozzle_empty_load;
                break;
            case DevExtruderState::EMPTY_UNLOAD:
                extruder_bmp = m_extruder_single_nozzle_empty_unload;
                break;
            default: break;
        }

        if (extruder_bmp) { dc.DrawBitmap(extruder_bmp->bmp(), pot.x - extruder_bmp->GetBmpWidth() / 2, (size.y - extruder_bmp->GetBmpHeight()) / 2); }
    }
}


FeedDirectionDialog::FeedDirectionDialog(wxWindow* parent,
                                        const int extruderNum,
                                        const std::string& printer_type)
    : wxDialog(parent, wxID_ANY, "", wxDefaultPosition, wxDefaultSize),
    m_extruder_num(extruderNum),
    m_printer_type(printer_type)
{
    SetBackgroundColour(wxColour("#FFFFFF"));
    SetMaxSize(wxSize(FromDIP(360), FromDIP(207)));
    SetMinSize(wxSize(FromDIP(360), FromDIP(207)));
    SetSize(wxSize(FromDIP(360), FromDIP(207)));

    wxBoxSizer* mainSizer = new wxBoxSizer(wxVERTICAL);

    wxGridSizer* topSizer = new wxGridSizer (1, 3, FromDIP(5), 0);

    m_radioHelper = new wxRadioButton(this, wxID_ANY, wxT(""), wxDefaultPosition, wxDefaultSize, wxRB_GROUP);
    m_leftRadio = new wxRadioButton(this, wxID_ANY,
        _L(DevPrinterConfigUtil::get_toolhead_display_name(m_printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
    m_rightRadio = new wxRadioButton(this, wxID_ANY,
        _L(DevPrinterConfigUtil::get_toolhead_display_name(m_printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
    m_radioHelper->Show(false);
    m_radioHelper->SetCanFocus(false);

    m_leftRadio->SetForegroundColour(*wxBLACK);
    m_rightRadio->SetForegroundColour(*wxBLACK);

    topSizer->Add(m_leftRadio, 0, wxALIGN_CENTER | wxALL, FromDIP(20));
    m_extruderImage = new DevExtruderImage(this, wxID_ANY, m_extruder_num);
    topSizer->Add(m_extruderImage, 0, wxALIGN_CENTER | wxALL, FromDIP(5));
    topSizer->Add(m_rightRadio, 0, wxALIGN_CENTER | wxALL, FromDIP(20));

    mainSizer->AddStretchSpacer(1);
    mainSizer->Add(topSizer, 1, wxEXPAND);
    mainSizer->AddStretchSpacer(1);

    wxBoxSizer* bottomSizer = new wxBoxSizer(wxHORIZONTAL);
    m_confirmBtn = new Button(this, _L("Confirm"));
    m_confirmBtn->SetSize(wxSize(FromDIP(80), FromDIP(32)));
    m_confirmBtn->Enable(false);
    m_confirmBtn->SetFont(::Label::Body_14);
    bottomSizer->Add(m_confirmBtn, 0, wxALIGN_RIGHT);

    mainSizer->Add(bottomSizer, 0, wxALIGN_RIGHT | wxBOTTOM | wxRIGHT, FromDIP(10));

    SetSizer(mainSizer);
    Layout();
    Centre(wxBOTH);

    m_lastChecked = m_radioHelper;
    m_confirmBtn->Bind(wxEVT_BUTTON, &FeedDirectionDialog::OnConfirm, this);
    m_leftRadio->Bind(wxEVT_RADIOBUTTON, &FeedDirectionDialog::OnRadioClicked, this);
    m_rightRadio->Bind(wxEVT_RADIOBUTTON, &FeedDirectionDialog::OnRadioClicked, this);
}

void FeedDirectionDialog::OnConfirm(wxCommandEvent& event)
{
    EndModal(wxID_OK);
}

void FeedDirectionDialog::OnRadioClicked(wxCommandEvent& evt)
{
    auto clicked = static_cast<wxRadioButton*>(evt.GetEventObject());
    m_load_extruder_id = std::nullopt;
    if (clicked == m_lastChecked)
    {
        m_radioHelper->SetValue(true);
        m_lastChecked = m_radioHelper;
        m_confirmBtn->Enable(false);
        m_extruderImage->update(DevExtruderState::EMPTY_LOAD, DevExtruderState::EMPTY_LOAD);
        m_extruderImage->setExtruderUsed("");

    }
    else
    {
        clicked->SetValue(true);
        m_lastChecked = clicked;
        m_confirmBtn->Enable(true);

        if (clicked == m_leftRadio)
        {
            m_extruderImage->update(DevExtruderState::FILLED_LOAD, DevExtruderState::EMPTY_LOAD);
            m_extruderImage->setExtruderUsed("left");
            m_load_extruder_id = 1;
            {
                SetTitle(format_wxstr(_L("Load %1% to %2%"), m_filament_id, _L(DevPrinterConfigUtil::get_toolhead_display_name(m_printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::LowerCase))));
            }
        }
        else if (clicked == m_rightRadio)
        {
            m_extruderImage->update(DevExtruderState::EMPTY_LOAD, DevExtruderState::FILLED_LOAD);
            m_extruderImage->setExtruderUsed("right");
            m_load_extruder_id = 0;
            {
                SetTitle(format_wxstr(_L("Load %1% to %2%"), m_filament_id, _L(DevPrinterConfigUtil::get_toolhead_display_name(m_printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::LowerCase))));
            }
        }
    }
    m_leftRadio->Refresh();
    m_rightRadio->Refresh();
    Fit();
    Update();
}

std::optional<int> FeedDirectionDialog::GetExtruderID()
{
    if (m_extruderImage)
    {
        return m_load_extruder_id;
    }
    return std::nullopt;
}

wxString FeedDirectionDialog::calcTrayName(MachineObject* obj, const std::string& amsID, const std::string& slotID)
{
    if (amsID.empty() || slotID.empty() || !obj)
        return wxString();

    auto filaSys = obj->GetFilaSystem();
    if (!filaSys)
        return wxString();

    DevAms* ams = filaSys->GetAmsById(amsID);
    if (!ams)
        return wxString();

    int ams_id_int  = std::stoi(amsID);
    int slot_id_int = std::stoi(slotID);
    int tray_id     = 0;

    // Orca: DevAms::AmsType is the local enum (AMS / AMS_LITE / N3F / N3S); it has no EXT_SPOOL
    // member, and external/virtual spools are not real DevAms objects (GetAmsById returns nullptr
    // above), so the EXT_SPOOL branch from upstream is unnecessary here.
    if (ams->GetAmsType() == DevAms::AMS || ams->GetAmsType() == DevAms::AMS_LITE || ams->GetAmsType() == DevAms::N3F) {
        tray_id = ams_id_int * 4 + slot_id_int;
    } else if (ams->GetAmsType() == DevAms::N3S) {
        tray_id = ams_id_int + slot_id_int;
    } else {
        return wxString();
    }

    return wxGetApp().transition_tridid(tray_id, obj);
}

void FeedDirectionDialog::SetExtruderMapping(MachineObject* obj,
                                             const std::string& currAmsId,
                                             const std::string& currSlotId,
                                             const std::vector<std::pair<std::string, std::string>>& extruderSlots)
{
    wxString filamentID = calcTrayName(obj, currAmsId, currSlotId);
    if (filamentID.empty())
        return;

    m_filament_id = filamentID;
    SetTitle(wxString::Format(_L("Load %s"), filamentID));

    std::vector<wxString> extruderMapping(extruderSlots.size());
    for (size_t i = 0; i < extruderSlots.size(); ++i) {
        if (!extruderSlots[i].first.empty())
            extruderMapping[i] = calcTrayName(obj, extruderSlots[i].first, extruderSlots[i].second);
    }

    if (extruderMapping.size() > 1 && extruderMapping[1] == filamentID) //left extruder
    {
        m_leftRadio->Enable(false);
        m_confirmBtn->Enable(false);
        m_extruderImage->update(DevExtruderState::EMPTY_LOAD, DevExtruderState::EMPTY_LOAD);
        m_extruderImage->setExtruderUsed("right");
    }
    else if (!extruderMapping.empty() && extruderMapping[0] == filamentID) //right extruder
    {
        m_rightRadio->Enable(false);
        m_confirmBtn->Enable(false);
        m_extruderImage->update(DevExtruderState::EMPTY_LOAD, DevExtruderState::EMPTY_LOAD);
        m_extruderImage->setExtruderUsed("left");
    }
    else
    {
        m_radioHelper->SetValue(true);
        m_lastChecked = m_radioHelper;
        m_confirmBtn->Enable(false);
        m_extruderImage->update(DevExtruderState::EMPTY_LOAD, DevExtruderState::EMPTY_LOAD);
        m_extruderImage->setExtruderUsed("");
    }
}

}} // namespace Slic3r::GUI
