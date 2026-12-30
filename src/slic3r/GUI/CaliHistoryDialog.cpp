#include "CaliHistoryDialog.hpp"
#include "I18N.hpp"

#include "libslic3r/Utils.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "format.hpp"
#include "MsgDialog.hpp"
#include "slic3r/Utils/CalibUtils.hpp"
#include "Widgets/DialogButtons.hpp"
#include "libslic3r/Config.hpp"
#include <boost/log/trivial.hpp>
#include <slic3r/GUI/DeviceManager.hpp>
#include <string>
#include <vector>
#include "libslic3r/calib.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/event.h>
#include <wx/dialog.h>
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/SwitchButton.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/AMSItem.hpp"
#include <array>
#include <cstdlib>
#include <cassert>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <algorithm>
#include <cmath>
#include <wx/arrstr.h>
#include <set>
#include <sstream>
#include <ios>
#include <iomanip>
#include <cstddef>
#include <cstdint>
#include <wx/gbsizer.h>
#include <wx/gdicmn.h>
#include <wx/display.h>
#include <wx/window.h>
#include <wx/tglbtn.h>
#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/sizer.h>
#include <wx/string.h>

#include "Plater.hpp"
#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevConfigUtil.h"
#include "DeviceCore/DevNozzleSystem.h"
#include "DeviceCore/DevNozzleRack.h"

namespace Slic3r {
namespace GUI {


#define HISTORY_WINDOW_SIZE                wxSize(FromDIP(700), FromDIP(600))
#define EDIT_HISTORY_DIALOG_INPUT_SIZE     wxSize(FromDIP(160), FromDIP(24))
#define NEW_HISTORY_DIALOG_INPUT_SIZE      wxSize(FromDIP(250), FromDIP(24))
#define HISTORY_WINDOW_ITEMS_COUNT         6

enum CaliColumnType : int {
    Cali_Name = 0,
    Cali_Filament,
    Cali_Nozzle_ID,
    Cali_Nozzle,
    Cali_K_Value,
    Cali_Delete,
    Cali_Edit,
    Cali_Type_Count
};

// Orca: derive nozzle-volume support from the machine preset's nozzle_volume array
// rather than a live device-capability query, to avoid flipping the Nozzle-Flow column
// visibility on shipping printers (H2D/X1/P1/A1).
bool support_nozzle_volume(const MachineObject* obj)
{
    if (!obj)
        return false;
    Preset * machine_preset = get_printer_preset(obj);
    if (machine_preset) {
        int extruder_nums = machine_preset->config.option<ConfigOptionFloatsNullable>("nozzle_diameter")->values.size();
        auto nozzle_volume_opt = machine_preset->config.option<ConfigOptionFloatsNullable>("nozzle_volume");
        if (nozzle_volume_opt) {
            int printer_variant_size = nozzle_volume_opt->values.size();
            return (printer_variant_size / extruder_nums) > 1;
        }
    }
    return false;
}

// Rack hotend position code -> label: 0 = fixed ("R"); >=0x10 = rack slot number; else N/A.
static wxString nozzle_id_code_to_string(int code)
{
    if (code == 0) {
        return "R";
    } else if (code >= 0x10) {
        return wxString::Format("%d", code - 0x10 + 1);
    } else {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << "Nozzle position id is -1 or invalid.";
        return "N/A";
    }
}

static wxString get_preset_name_by_filament_id(std::string filament_id)
{
    auto preset_bundle = wxGetApp().preset_bundle;
    auto collection = &preset_bundle->filaments;
    wxString preset_name = "";
    for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); it++) {
        if (filament_id.compare(it->filament_id) == 0) {
            auto preset_parent = collection->get_preset_parent(*it);
            if (preset_parent) {
                if (preset_parent->is_system) {
                    if (!preset_parent->alias.empty())
                        preset_name = from_u8(preset_parent->alias);
                    else
                        preset_name = from_u8(preset_parent->name);
                }
                else { // is custom created filament
                    std::string name_str = preset_parent->name;
                    preset_name = from_u8(name_str.substr(0, name_str.find(" @")));
                }
            }
            else {
                if (it->is_system) {
                    if (!it->alias.empty())
                        preset_name = from_u8(it->alias);
                    else
                        preset_name = from_u8(it->name);
                }
                else { // is custom created filament
                    std::string name_str = it->name;
                    preset_name = from_u8(name_str.substr(0, name_str.find(" @")));
                }
            }
        }
    }
    return preset_name;
}

HistoryWindow::HistoryWindow(wxWindow* parent, const std::vector<PACalibResult>& calib_results_history, bool& show)
    : DPIDialog(parent, wxID_ANY, _L("Flow Dynamics Calibration Result"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_calib_results_history(calib_results_history)
    , m_show_history_dialog(show)
{
    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    auto scroll_window = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHSCROLL | wxVSCROLL);
    scroll_window->SetScrollRate(5, FromDIP(20));
    scroll_window->SetBackgroundColour(*wxWHITE);
    scroll_window->SetMinSize(HISTORY_WINDOW_SIZE);
    scroll_window->SetSize(HISTORY_WINDOW_SIZE);
    scroll_window->SetMaxSize(HISTORY_WINDOW_SIZE);

    auto scroll_sizer = new wxBoxSizer(wxVERTICAL);
    scroll_window->SetSizer(scroll_sizer);

    Button *   mew_btn = new Button(scroll_window, _L("New"));
    mew_btn->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
    mew_btn->Bind(wxEVT_BUTTON, &HistoryWindow::on_click_new_button, this);

    scroll_sizer->Add(mew_btn, 0, wxLEFT, FromDIP(20));
    scroll_sizer->AddSpacer(FromDIP(15));

    m_extruder_switch_btn = new SwitchButton(scroll_window);
    m_extruder_switch_btn->SetBackgroundColour(wxColour(0, 150, 136));
    m_extruder_switch_btn->SetMinSize(wxSize(FromDIP(120), FromDIP(24)));
    m_extruder_switch_btn->SetMaxSize(wxSize(FromDIP(120), FromDIP(24)));
    m_extruder_switch_btn->SetLabels(_L("Left Nozzle"), _L("Right Nozzle"));
    m_extruder_switch_btn->Bind(wxEVT_TOGGLEBUTTON, &HistoryWindow::on_switch_extruder, this);
    m_extruder_switch_btn->SetValue(false);
    scroll_sizer->Add(m_extruder_switch_btn, 0, wxCENTER | wxALL, FromDIP(10));

    // Takes the left and right switch's place on a printer with more than two tools (on_device_connected).
    m_tool_picker = new MultiSwitchButton(scroll_window);
    m_tool_picker->SetFitToOptions();
    m_tool_picker->Hide();
    m_tool_picker->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, &HistoryWindow::on_pick_tool, this);
    scroll_sizer->Add(m_tool_picker, 0, wxCENTER | wxALL, FromDIP(10));
    scroll_sizer->AddSpacer(10);

    wxPanel* comboBox_panel = new wxPanel(scroll_window);
    comboBox_panel->SetBackgroundColour(wxColour(238, 238, 238));
    auto comboBox_sizer = new wxBoxSizer(wxVERTICAL);
    comboBox_panel->SetSizer(comboBox_sizer);
    comboBox_sizer->AddSpacer(10);

    auto nozzle_dia_title = new Label(comboBox_panel, _L("Nozzle Diameter"));
    nozzle_dia_title->SetFont(Label::Head_14);
    comboBox_sizer->Add(nozzle_dia_title, 0, wxLEFT | wxRIGHT, FromDIP(15));
    comboBox_sizer->AddSpacer(10);

    m_comboBox_nozzle_dia = new ComboBox(comboBox_panel, wxID_ANY, "", wxDefaultPosition, wxSize(-1, FromDIP(24)), 0, nullptr, wxCB_READONLY);
    comboBox_sizer->Add(m_comboBox_nozzle_dia, 0, wxLEFT | wxEXPAND | wxRIGHT, FromDIP(15));
    comboBox_sizer->AddSpacer(10);

    scroll_sizer->Add(comboBox_panel, 0, wxEXPAND | wxRIGHT, FromDIP(10));

    scroll_sizer->AddSpacer(FromDIP(15));

    wxPanel* tips_panel = new wxPanel(scroll_window, wxID_ANY);
    tips_panel->SetBackgroundColour(*wxWHITE);
    auto tips_sizer = new wxBoxSizer(wxVERTICAL);
    tips_panel->SetSizer(tips_sizer);
    m_tips = new Label(tips_panel, "");
    m_tips->SetForegroundColour({ 145, 145, 145 });
    tips_sizer->Add(m_tips, 0, wxEXPAND);

    scroll_sizer->Add(tips_panel, 0, wxEXPAND);

    scroll_sizer->AddSpacer(FromDIP(15));

    m_history_data_panel = new wxPanel(scroll_window);
    m_history_data_panel->SetBackgroundColour(*wxWHITE);

    scroll_sizer->Add(m_history_data_panel, 1, wxEXPAND);

    main_sizer->Add(scroll_window, 1, wxEXPAND | wxALL, FromDIP(10));

    SetSizer(main_sizer);
    Layout();
    main_sizer->Fit(this);
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);

    m_comboBox_nozzle_dia->Bind(wxEVT_COMBOBOX, &HistoryWindow::on_select_nozzle, this);

    m_refresh_timer = new wxTimer();
    m_refresh_timer->SetOwner(this);
    m_refresh_timer->Start(200);
    Bind(wxEVT_TIMER, &HistoryWindow::on_timer, this);

    m_show_history_dialog = true;
}

HistoryWindow::~HistoryWindow()
{
    m_refresh_timer->Stop();
    m_show_history_dialog = false;
}

void HistoryWindow::sync_history_result(MachineObject* obj)
{
    BOOST_LOG_TRIVIAL(info) << "sync_history_result";

    m_calib_results_history.clear();
    if (obj) {
        if (picks_tool()) {
            const int tool = m_tool_picker->GetSelection();
            for (const PACalibResult &pa_result : obj->pa_calib_tab)
                if (pa_result.extruder_id == tool)
                    m_calib_results_history.emplace_back(pa_result);
        } else if (obj->is_multi_extruders()) {
            for (const PACalibResult &pa_result : obj->pa_calib_tab) {
                if (pa_result.extruder_id == 0 && m_extruder_switch_btn->GetValue()) {
                    // left extruder
                    m_calib_results_history.emplace_back(pa_result);
                } else if (pa_result.extruder_id == 1 && !m_extruder_switch_btn->GetValue()) {
                    // right extruder
                    m_calib_results_history.emplace_back(pa_result);
                }
            }
        }
        else {
            m_calib_results_history = obj->pa_calib_tab;
        }
        // The printer's table holds every nozzle diameter's entries; the window shows the one picked.
        {
            const long shown = std::lround(get_nozzle_value() * 100.0f);
            m_calib_results_history.erase(std::remove_if(m_calib_results_history.begin(), m_calib_results_history.end(),
                                                         [shown](const PACalibResult& entry) {
                                                             return std::lround(entry.nozzle_diameter * 100.0f) != shown;
                                                         }),
                                          m_calib_results_history.end());
        }
    }

    if (m_calib_results_history.empty()) {
        m_tips->SetLabel(_L("No History Result"));
        return;
    }
    else {
        m_tips->SetLabel(_L("Success to get history result"));
    }
    m_tips->Refresh();

    sync_history_data();
}

void HistoryWindow::on_device_connected(MachineObject* obj)
{
    if (!obj) {
        return;
    }

    // The picker starts on the tool the printer uses, else on the first. It is filled before curr_obj
    // is set, so that selection reads nothing: the nozzle event posted below reads the table.
    const std::vector<wxString> tools = obj->tool_picker_names();
    if (!tools.empty()) {
        m_tool_picker->SetOptions(tools);
        const int current = obj->GetExtderSystem()->GetCurrentExtderId();
        m_tool_picker->SetSelection(current >= 0 && current < int(tools.size()) ? current : 0);
    }
    m_tool_picker->Show(!tools.empty());

    curr_obj = obj;
    // init nozzle value
    static std::array<float, 4> nozzle_diameter_list = { 0.2f, 0.4f, 0.6f, 0.8f };
    int selection = 1;
    for (int i = 0; i < nozzle_diameter_list.size(); i++) {
        m_comboBox_nozzle_dia->AppendString(wxString::Format("%1.1f mm", nozzle_diameter_list[i]));
        if (abs(curr_obj->GetExtderSystem()->GetNozzleDiameter(0) - nozzle_diameter_list[i]) < 1e-3) {
            selection = i;
        }
    }
    m_comboBox_nozzle_dia->SetSelection(selection);

    m_extruder_switch_btn->SetLabels(
        _L(DevPrinterConfigUtil::get_toolhead_display_name(obj->printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)),
        _L(DevPrinterConfigUtil::get_toolhead_display_name(obj->printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)));

    if (obj->is_multi_extruders() && tools.empty())
        m_extruder_switch_btn->Show();
    else
        m_extruder_switch_btn->Hide();

    // trigger on_select nozzle
    wxCommandEvent evt(wxEVT_COMBOBOX);
    evt.SetEventObject(m_comboBox_nozzle_dia);
    wxPostEvent(m_comboBox_nozzle_dia, evt);
}

void HistoryWindow::on_timer(wxTimerEvent& event)
{
    update(curr_obj);
}

void HistoryWindow::update(MachineObject* obj)
{
    if (!obj) return;

    if (obj->cali_version != obj->last_cali_version) {
        if (obj->has_get_pa_calib_tab) {
            reqeust_history_result(obj);
        }
    }

    // sync when history is not empty
    if (obj->has_get_pa_calib_tab && m_calib_results_history.empty()) {
        sync_history_result(curr_obj);
    }
}

void HistoryWindow::on_select_nozzle(wxCommandEvent& evt)
{
    reqeust_history_result(curr_obj);
}

void HistoryWindow::on_switch_extruder(wxCommandEvent &evt)
{
    evt.Skip();
    reqeust_history_result(curr_obj);
}

void HistoryWindow::on_pick_tool(wxCommandEvent &evt)
{
    evt.Skip();
    reqeust_history_result(curr_obj);
}

void HistoryWindow::reqeust_history_result(MachineObject* obj)
{
    if (curr_obj) {
        // reset
        curr_obj->reset_pa_cali_history_result();
        m_calib_results_history.clear();
        sync_history_data();

        float nozzle_value = get_nozzle_value();
        if (nozzle_value > 0) {
            CalibUtils::emit_get_PA_calib_infos();
            m_tips->SetLabel(_L("Refreshing the previous Flow Dynamics Calibration records"));
            BOOST_LOG_TRIVIAL(info) << "request calib history";
        }
    }
}

void HistoryWindow::enbale_action_buttons(bool enable) {
    auto childern = m_history_data_panel->GetChildren();
    for (auto child : childern) {
        auto button = dynamic_cast<Button*>(child);
        if (button) {
            button->Enable(enable);
        }
    }
}

// A nozzle rack the printer reports support for (feature bit 60): the H2C's and the H3C's.
static bool has_nozzle_rack(const MachineObject* obj)
{
    if (!obj || !obj->GetNozzleSystem())
        return false;
    auto rack = obj->GetNozzleSystem()->GetNozzleRack();
    return rack && rack->IsSupported();
}

// The main extruder can carry a nozzle rack (H2C, H3C); the Nozzle-ID column only shows for it.
bool HistoryWindow::support_nozzle_id_column()
{
    // -1: a printer with one extruder, which has no extruder switch
    const int extruder_id = get_extruder_id();
    return (extruder_id == MAIN_EXTRUDER_ID || extruder_id == -1) && has_nozzle_rack(curr_obj);
}

void HistoryWindow::sync_history_data() {
    int column_idx = 0;

    Freeze();
    m_history_data_panel->DestroyChildren();
    m_history_data_panel->Enable();
    wxGridBagSizer* gbSizer;
    gbSizer = new wxGridBagSizer(FromDIP(0), FromDIP(50));
    gbSizer->SetFlexibleDirection(wxBOTH);
    gbSizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    m_history_data_panel->SetSizer(gbSizer, true);

    const bool has_nozzle_id = support_nozzle_id_column();

    auto title_name = new Label(m_history_data_panel, _L("Name"));
    title_name->SetFont(Label::Head_14);
    gbSizer->Add(title_name, {0, column_idx++ }, {1, 1}, wxBOTTOM, FromDIP(15));

    auto title_preset_name = new Label(m_history_data_panel, _L("Filament"));
    title_preset_name->SetFont(Label::Head_14);
    gbSizer->Add(title_preset_name, { 0, column_idx++ }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    if (has_nozzle_id) {
        auto nozzle_id_name = new Label(m_history_data_panel, _L("Nozzle ID"));
        nozzle_id_name->SetFont(Label::Head_14);
        {
            wxString chd_ext_name = _L(DevPrinterConfigUtil::get_toolhead_display_name(curr_obj->printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::LowerCase));
            nozzle_id_name->SetToolTip(wxString::Format(_L("Note: The hotend number on the %s is tied to the holder. When the hotend is moved to a new holder, its number will update automatically."), chd_ext_name));
        }
        gbSizer->Add(nozzle_id_name, {0, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
    }

    if (support_nozzle_volume(curr_obj)) {
        auto nozzle_name = new Label(m_history_data_panel, _L("Nozzle Flow"));
        nozzle_name->SetFont(Label::Head_14);
        gbSizer->Add(nozzle_name, {0, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
    }

    auto title_k = new Label(m_history_data_panel, _L("Factor K"));
    title_k->SetFont(Label::Head_14);
    gbSizer->Add(title_k, { 0, column_idx++ }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    // Hide
    //auto title_n = new Label(m_history_data_panel, wxID_ANY, _L("N"));
    //title_n->SetFont(Label::Head_14);
    //gbSizer->Add(title_n, { 0, 3 }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    auto title_action = new Label(m_history_data_panel, _L("Action"));
    title_action->SetFont(Label::Head_14);
    gbSizer->Add(title_action, {0, column_idx++}, {1, 1});

    // grid item num in row (Delete + Edit share one "Action" header)
    const int column_count = column_idx + 1;
    // reset column_idx for the data rows
    column_idx = 0;

    int i = 1;
    for (auto& result : m_calib_results_history) {
        auto name_value = new Label(m_history_data_panel, from_u8(result.name));

        wxString preset_name = get_preset_name_by_filament_id(result.filament_id);
        auto preset_name_value = new Label(m_history_data_panel, preset_name);

        auto k_str = wxString::Format("%.3f", result.k_value);
        auto n_str = wxString::Format("%.3f", result.n_coef);
        auto k_value = new Label(m_history_data_panel, k_str);
        auto n_value = new Label(m_history_data_panel, n_str);
        n_value->Hide();
        auto delete_button = new Button(m_history_data_panel, _L("Delete"));
        delete_button->SetStyle(ButtonStyle::Alert, ButtonType::Window);
        delete_button->Bind(wxEVT_BUTTON, [this, gbSizer, i, &result, column_count](auto& e) {
            if (m_ui_op_lock) {
                return;
            } else {
                m_ui_op_lock = true;
            }
            for (int j = 0; j < column_count; j++) {
                auto item = gbSizer->FindItemAtPosition({ i, j });
                if (item && item->GetWindow())
                    item->GetWindow()->Hide();
            }
            gbSizer->SetEmptyCellSize({ 0,0 });
            m_history_data_panel->Layout();
            m_history_data_panel->Fit();
            // The delete names the entry's own tool and nozzle, as the printer filed it.
            PACalibIndexInfo cali_info;
            cali_info.cali_idx           = result.cali_idx;
            cali_info.extruder_id        = result.extruder_id;
            cali_info.nozzle_id          = result.nozzle_id;
            cali_info.nozzle_diameter    = result.nozzle_diameter;
            cali_info.filament_id        = result.filament_id;
            cali_info.nozzle_pos_id      = result.nozzle_pos_id;
            cali_info.nozzle_sn          = result.nozzle_sn;
            CalibUtils::delete_PA_calib_result(cali_info);
            });

        auto edit_button = new Button(m_history_data_panel, _L("Edit"));
        edit_button->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
        edit_button->Bind(wxEVT_BUTTON, [this, result, k_value, name_value](auto& e) {
            if (m_ui_op_lock) return;

            PACalibResult result_buffer = result;
            result_buffer.k_value = stof(k_value->GetLabel().ToStdString());
            result_buffer.name = name_value->GetLabel().ToUTF8().data();
            EditCalibrationHistoryDialog dlg(this, result_buffer, curr_obj, m_calib_results_history);
            if (dlg.ShowModal() == wxID_OK) {
                auto new_result = dlg.get_result();

                wxString new_k_str = wxString::Format("%.3f", new_result.k_value);
                k_value->SetLabel(new_k_str);
                name_value->SetLabel(from_u8(new_result.name));

                new_result.tray_id = -1;
                CalibUtils::set_PA_calib_result({ new_result }, true);

                enbale_action_buttons(false);
            }
            });

        gbSizer->Add(name_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        gbSizer->Add(preset_name_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        if (has_nozzle_id) {
            wxString nozzle_id       = nozzle_id_code_to_string(result.nozzle_pos_id);
            auto     nozzle_id_label = new Label(m_history_data_panel, nozzle_id);
            gbSizer->Add(nozzle_id_label, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        }
        if (support_nozzle_volume(curr_obj)) {
            wxString nozzle_name       = get_nozzle_volume_type_name(result.nozzle_volume_type);
            auto     nozzle_name_label = new Label(m_history_data_panel, nozzle_name);
            gbSizer->Add(nozzle_name_label, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        }
        gbSizer->Add(k_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        //gbSizer->Add(n_value, { i, 3 }, { 1, 1 }, wxBOTTOM, FromDIP(15));
        gbSizer->Add(delete_button, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        gbSizer->Add(edit_button, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        column_idx = 0;
        i++;
        m_ui_op_lock = false;
    }

    wxGetApp().UpdateDlgDarkUI(this);

    fit_to_table();
    Thaw();
    // GTK measures the labels again once they are shown, wider than before: size the window again then.
    CallAfter([this] {
        const wxSize old_size = GetSize();
        fit_to_table();
        if (GetSize() != old_size)
            CentreOnParent();
    });
}

void HistoryWindow::fit_to_table()
{
    // Widen the window to the table, up to most of the screen, so the Delete and Edit buttons are not hidden
    // past the right edge: the Nozzle ID and Nozzle Flow columns make it wider than the default size.
    if (wxWindow *scroll_window = m_history_data_panel->GetParent()) {
        const int display     = wxDisplay::GetFromWindow(this);
        const int max_width   = display == wxNOT_FOUND ? HISTORY_WINDOW_SIZE.GetWidth()
                                                       : wxDisplay(unsigned(display)).GetClientArea().GetWidth() * 9 / 10;
        // The sizer, not the panel: the panel caches its best size, which goes stale once the labels widen.
        const int table_width = m_history_data_panel->GetSizer()->GetMinSize().GetWidth() + FromDIP(30);
        const wxSize size(std::clamp(table_width, HISTORY_WINDOW_SIZE.GetWidth(), std::max(max_width, HISTORY_WINDOW_SIZE.GetWidth())),
                          HISTORY_WINDOW_SIZE.GetHeight());
        scroll_window->SetMinSize(size);
        scroll_window->SetMaxSize(size);
        scroll_window->SetSize(size);
    }

    Layout();
    Fit();
}

float HistoryWindow::get_nozzle_value()
{
    double nozzle_value = 0.0;
    wxString nozzle_value_str = m_comboBox_nozzle_dia->GetValue();
    try {
        nozzle_value_str.ToDouble(&nozzle_value);
    }
    catch (...) {
        ;
    }

    return nozzle_value;
}

int HistoryWindow::get_extruder_id()
{
    if (!curr_obj) {
        assert(false);
        return 0;
    }
    if (!curr_obj->is_multi_extruders() || !m_extruder_switch_btn)
        return -1;
    if (picks_tool())
        return m_tool_picker->GetSelection();

    bool is_left = !m_extruder_switch_btn->GetValue();
    bool main_on_left = curr_obj->is_main_extruder_on_left();

    if (is_left == main_on_left) {
        return 0;
    }

    return 1;
}

void HistoryWindow::on_click_new_button(wxCommandEvent& event)
{
    if (curr_obj && curr_obj->get_printer_series() == PrinterSeries::SERIES_P1P && m_calib_results_history.size() >= 16) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L_PLURAL("This machine type can only hold %d historical result per nozzle.", "This machine type can only hold %d historical results per nozzle.", 16), 16), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    NewCalibrationHistoryDialog dlg(this, m_calib_results_history);
    dlg.ShowModal();
}

EditCalibrationHistoryDialog::EditCalibrationHistoryDialog(wxWindow                        *parent,
                                                           const PACalibResult             &result,
                                                           const MachineObject             *obj,
                                                           const std::vector<PACalibResult> history_results)
    : DPIDialog(parent, wxID_ANY, _L("Edit Flow Dynamics Calibration"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_new_result(result)
    , m_history_results(history_results)
    , m_old_name(result.name)
{
    curr_obj = obj;

    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    auto top_panel = new wxPanel(this);
    top_panel->SetBackgroundColour(*wxWHITE);
    auto panel_sizer = new wxBoxSizer(wxVERTICAL);
    top_panel->SetSizer(panel_sizer);

    auto flex_sizer = new wxFlexGridSizer(0, 2, FromDIP(15), FromDIP(30));
    flex_sizer->SetFlexibleDirection(wxBOTH);
    flex_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    Label* name_title = new Label(top_panel, _L("Name"));
    m_name_value = new TextInput(top_panel, from_u8(m_new_result.name), "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    flex_sizer->Add(name_title);
    flex_sizer->Add(m_name_value);

    Label* preset_name_title = new Label(top_panel, _L("Filament"));
    wxString preset_name = get_preset_name_by_filament_id(result.filament_id);
    Label* preset_name_value = new Label(top_panel, preset_name);
    flex_sizer->Add(preset_name_title);
    flex_sizer->Add(preset_name_value);

    if (obj && obj->is_multi_extruders()) {

        Label   *extruder_name_title = new Label(top_panel, _L("Extruder"));
        wxString extruder_name       = _L(DevPrinterConfigUtil::get_toolhead_display_name(
            obj->printer_type, result.extruder_id, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true));
        Label   *extruder_name_value   = new Label(top_panel, extruder_name);
        flex_sizer->Add(extruder_name_title);
        flex_sizer->Add(extruder_name_value);
    }

    if (has_nozzle_rack(obj) && result.extruder_id == MAIN_EXTRUDER_ID) {
        Label*   nozzle_id_title = new Label(top_panel, _L("Nozzle ID"));
        wxString nozzle_id       = nozzle_id_code_to_string(result.nozzle_pos_id);
        Label*   nozzle_id_value = new Label(top_panel, nozzle_id);
        flex_sizer->Add(nozzle_id_title);
        flex_sizer->Add(nozzle_id_value);
    }

    if (support_nozzle_volume(curr_obj)) {
        Label                 *nozzle_name_title = new Label(top_panel, _L("Nozzle"));
        wxString               nozzle_name;
        const ConfigOptionDef *nozzle_volume_type_def = print_config_def.get("nozzle_volume_type");
        if (nozzle_volume_type_def && nozzle_volume_type_def->enum_keys_map) {
            for (auto iter = nozzle_volume_type_def->enum_keys_map->begin(); iter != nozzle_volume_type_def->enum_keys_map->end(); ++iter) {
                if (iter->second == result.nozzle_volume_type) {
                    nozzle_name = _L(iter->first);
                    break;
                }
            }
        }
        Label *nozzle_name_value = new Label(top_panel, nozzle_name);
        flex_sizer->Add(nozzle_name_title);
        flex_sizer->Add(nozzle_name_value);
    }

    Label* k_title = new Label(top_panel, _L("Factor K"));
    auto k_str = wxString::Format("%.3f", m_new_result.k_value);
    m_k_value = new TextInput(top_panel, k_str, "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);
    flex_sizer->Add(k_title);
    flex_sizer->Add(m_k_value);

    // Hide:
    //Label* n_title = new Label(top_panel, _L("Factor N"));
    //TextInput* n_value = new TextInput(top_panel, n, "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);
    //flex_sizer->Add(n_title);
    //flex_sizer->Add(n_value);

    panel_sizer->Add(flex_sizer);

    panel_sizer->AddSpacer(FromDIP(25));

    auto dlg_btns = new DialogButtons(top_panel, {"OK", "Cancel"});
    dlg_btns->GetOK()->SetLabel(_L("Save"));
    dlg_btns->GetOK()->Bind(wxEVT_BUTTON, &EditCalibrationHistoryDialog::on_save, this);
    dlg_btns->GetCANCEL()->Bind(wxEVT_BUTTON, &EditCalibrationHistoryDialog::on_cancel, this);
    panel_sizer->Add(dlg_btns, 0, wxEXPAND, 0);

    main_sizer->Add(top_panel, 1, wxEXPAND | wxALL, FromDIP(20));

    SetSizerAndFit(main_sizer);
    Layout();
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);
}

EditCalibrationHistoryDialog::~EditCalibrationHistoryDialog() {
}

PACalibResult EditCalibrationHistoryDialog::get_result() {
    return m_new_result;
}

void EditCalibrationHistoryDialog::on_save(wxCommandEvent& event) {
    wxString name = m_name_value->GetTextCtrl()->GetValue();
    if (!CalibUtils::validate_input_name(name))
        return;

    m_new_result.name = m_name_value->GetTextCtrl()->GetValue().ToUTF8().data();

    float k = 0.0f;
    if (!CalibUtils::validate_input_k_value(m_k_value->GetTextCtrl()->GetValue(), &k)) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L("Please input a valid value (K in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }
    wxString k_str = wxString::Format("%.3f", k);
    m_k_value->GetTextCtrl()->SetValue(k_str);
    m_new_result.k_value = k;

    if (m_new_result.name != m_old_name) {
        auto iter = std::find_if(m_history_results.begin(), m_history_results.end(), [this](const PACalibResult &item) {
            bool has_same_name = item.name == m_new_result.name && item.filament_id == m_new_result.filament_id;
            if (curr_obj && curr_obj->is_multi_extruders()) {
                has_same_name &= (item.extruder_id == m_new_result.extruder_id);
            }
            if (support_nozzle_volume(curr_obj)) {
                has_same_name &= (item.nozzle_volume_type == m_new_result.nozzle_volume_type);
            }
            return has_same_name;
        });

        if (iter != m_history_results.end()) {
            wxString duplicate_name_info = wxString::Format(_L("Within the same extruder, the name '%s' must be unique when the filament type, nozzle diameter, and nozzle flow "
                                                               "are identical. Please choose a different name."),
                                                            m_new_result.name);
            MessageDialog msg_dlg(nullptr, duplicate_name_info, wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
    }

    EndModal(wxID_OK);
}

void EditCalibrationHistoryDialog::on_cancel(wxCommandEvent& event) {
    EndModal(wxID_CANCEL);
}

void EditCalibrationHistoryDialog::on_dpi_changed(const wxRect& suggested_rect)
{
}

wxArrayString NewCalibrationHistoryDialog::get_all_filaments(const MachineObject *obj)
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;

    wxArrayString         filament_items;
    std::set<std::string> filament_id_set;
    std::ostringstream    stream;
    // If the machine didn't report a nozzle diameter (0.0 = unknown), fall back to the currently
    // selected printer preset so the filament list isn't empty.
    float machine_diameter = obj->GetExtderSystem()->GetNozzleDiameter(0);
    if (machine_diameter == 0.0f && preset_bundle) {
        const ConfigOption *opt = preset_bundle->printers.get_selected_preset().config.option("nozzle_diameter");
        if (opt) machine_diameter = static_cast<const ConfigOptionFloats *>(opt)->values[0];
    }
    stream << std::fixed << std::setprecision(1) << machine_diameter;
    std::string nozzle_diameter_str = stream.str();

    if (preset_bundle) {
        // OrcaSonar's model id is optional; the helper falls back to the selected profile
        // so the list is never empty.
        const std::string filament_printer_model = resolve_filament_printer_model(obj->printer_type, preset_bundle);
        if (filament_printer_model.empty())
            return filament_items;

        BOOST_LOG_TRIVIAL(trace) << "system_preset_bundle filament number=" << preset_bundle->filaments.size();
        for (Preset *filament_it : preset_bundle->get_filament_presets_for_machine(
                 filament_printer_model, nozzle_diameter_str, obj->is_support_user_preset)) {
            if (!filament_id_set.insert(filament_it->filament_id).second)
                continue;
            const std::string alias = preset_bundle->filaments.get_preset_alias(*filament_it, true);
            if (alias.empty())
                continue;

            filament_items.push_back(from_u8(alias));
            FilamentInfos filament_infos;
            filament_infos.filament_id = filament_it->filament_id;
            filament_infos.setting_id  = filament_it->setting_id;
            map_filament_items[alias]  = filament_infos;
        }
    }
    return filament_items;
}

NewCalibrationHistoryDialog::NewCalibrationHistoryDialog(wxWindow *parent, const std::vector<PACalibResult> history_results)
    : DPIDialog(parent, wxID_ANY, _L("New Flow Dynamic Calibration"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_history_results(history_results)
{
    Slic3r::DeviceManager *dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev)
        return;
    MachineObject *obj = dev->get_selected_machine();
    if (!obj)
        return;

    curr_obj = obj;

    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    auto top_panel = new wxPanel(this);
    top_panel->SetBackgroundColour(*wxWHITE);
    auto panel_sizer = new wxBoxSizer(wxVERTICAL);
    top_panel->SetSizer(panel_sizer);

    auto flex_sizer = new wxFlexGridSizer(0, 2, FromDIP(15), FromDIP(30));
    flex_sizer->SetFlexibleDirection(wxBOTH);
    flex_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    Label *name_title = new Label(top_panel, _L("Name"));
    m_name_value      = new TextInput(top_panel, "", "", "", wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    // Name
    flex_sizer->Add(name_title);
    flex_sizer->Add(m_name_value);

    Label *  preset_name_title = new Label(top_panel, _L("Filament"));
    m_comboBox_filament = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);

    wxArrayString filament_items = get_all_filaments(obj);
    m_comboBox_filament->Set(filament_items);
    m_comboBox_filament->SetSelection(-1);
    m_comboBox_filament->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &event) {
        event.Skip();
        update_default_slot();
    });

    // Filament
    flex_sizer->Add(preset_name_title);
    flex_sizer->Add(m_comboBox_filament);

    if (curr_obj->is_multi_extruders())
    {
        Label *extruder_name_title = new Label(top_panel, _L("Extruder"));
        m_comboBox_extruder      = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        wxArrayString extruder_items;
        // With more than two tools, one entry per tool, as the Device tab names them.
        const std::vector<wxString> tools = curr_obj->tool_picker_names();
        if (!tools.empty()) {
            for (const wxString &tool : tools)
                extruder_items.push_back(tool);
            m_comboBox_extruder->Bind(wxEVT_COMBOBOX, &NewCalibrationHistoryDialog::on_select_tool, this);
        } else {
            extruder_items.push_back(_L(DevPrinterConfigUtil::get_toolhead_display_name(
                curr_obj->printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
            extruder_items.push_back(_L(DevPrinterConfigUtil::get_toolhead_display_name(
                curr_obj->printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
        }
        m_comboBox_extruder->Set(extruder_items);
        m_comboBox_extruder->SetSelection(-1);
        flex_sizer->Add(extruder_name_title);
        flex_sizer->Add(m_comboBox_extruder);
    }

    // A manual entry names the slot pair the printer files it under, so the user picks
    // one of the slots present now instead of the default (0, 0).
    {
        Label *slot_title    = new Label(top_panel, _L("Slot"));
        m_comboBox_slot      = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        build_slot_choices();
        for (const SlotChoice &choice : m_slot_choices)
            m_comboBox_slot->AppendString(slot_automation_name(curr_obj, std::to_string(choice.ams_id), std::to_string(choice.slot_id)));
        m_comboBox_slot->SetSelection(-1);
        flex_sizer->Add(slot_title);
        flex_sizer->Add(m_comboBox_slot);
    }

    // Nozzle ID (rack printers only): choose the hotend position this manual record belongs to.
    if (has_nozzle_rack(curr_obj)) {
        auto rack = curr_obj->GetNozzleSystem()->GetNozzleRack();
        Label *nozzle_id_title = new Label(top_panel, _L("Nozzle ID"));
        m_comboBox_nozzle_id   = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        m_comboBox_nozzle_id->Bind(wxEVT_COMMAND_COMBOBOX_SELECTED, &NewCalibrationHistoryDialog::on_select_nozzle_pos, this);

        if (rack->IsDirectConnectedRack()) {
            // every hotend has a rack address, the one on the toolhead too
            for (int addr = 0; addr < rack->GetTotalRackNozzleCount(); ++addr) {
                const auto nozzle = curr_obj->GetNozzleSystem()->GetNozzleByAddrId(addr);
                if (nozzle && nozzle->IsNormal())
                    m_comboBox_nozzle_id->Append(wxString::Format("%d", addr + 1), wxNullBitmap, new int{RACK_NOZZLE_POS_BASE | addr});
            }
        } else {
            auto main_extder = curr_obj->GetExtderSystem()->GetExtderById(MAIN_EXTRUDER_ID);
            int  r_nozzle_id = main_extder ? main_extder->GetNozzleId() : 0;
            auto r_nozzle    = curr_obj->GetNozzleSystem()->GetExtNozzle(r_nozzle_id);
            if (r_nozzle.IsNormal()) {
                m_comboBox_nozzle_id->Append("R", wxNullBitmap, new int{0});
            }
            for (auto nozzle_item : rack->GetRackNozzles()) {
                if (nozzle_item.second.IsNormal()) {
                    m_comboBox_nozzle_id->Append(wxString::Format("%d", nozzle_item.first + 1), wxNullBitmap, new int{RACK_NOZZLE_POS_BASE | nozzle_item.first});
                }
            }
        }
        m_comboBox_nozzle_id->SetSelection(-1);
        flex_sizer->Add(nozzle_id_title);
        flex_sizer->Add(m_comboBox_nozzle_id);
    }

    if (support_nozzle_volume(curr_obj)) {
        Label *nozzle_name_title = new Label(top_panel, _L("Nozzle"));
        m_comboBox_nozzle_type   = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        // The labels are in display order, not enum order (E3D High Flow is 5 but the fifth label), so each
        // item carries its NozzleVolumeType as client data.
        const ConfigOptionDef *nozzle_volume_type_def = print_config_def.get("nozzle_volume_type");
        if (nozzle_volume_type_def && nozzle_volume_type_def->enum_keys_map) {
            for (size_t i = 0; i < nozzle_volume_type_def->enum_labels.size(); ++i)
                m_comboBox_nozzle_type->Append(_L(nozzle_volume_type_def->enum_labels[i]), wxNullBitmap,
                                               (void *) (intptr_t) nozzle_volume_type_def->enum_keys_map->at(nozzle_volume_type_def->enum_values[i]));
        }
        m_comboBox_nozzle_type->SetSelection(-1);
        flex_sizer->Add(nozzle_name_title);
        flex_sizer->Add(m_comboBox_nozzle_type);
    }

    Label *nozzle_diameter_title = new Label(top_panel, _L("Nozzle Diameter"));
    m_comboBox_nozzle_diameter = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
    static std::array<float, 4> nozzle_diameter_list = {0.2f, 0.4f, 0.6f, 0.8f};
    for (int i = 0; i < nozzle_diameter_list.size(); i++) {
        m_comboBox_nozzle_diameter->AppendString(wxString::Format("%1.1f mm", nozzle_diameter_list[i]));
        if (abs(obj->GetExtderSystem()->GetNozzleDiameter(0) - nozzle_diameter_list[i]) < 1e-3) {
            m_comboBox_nozzle_diameter->SetSelection(i);
        }
    }

    // Nozzle Diameter
    flex_sizer->Add(nozzle_diameter_title);
    flex_sizer->Add(m_comboBox_nozzle_diameter);

    Label *k_title = new Label(top_panel, _L("Factor K"));
    auto   k_str   = wxString::Format("%.3f", m_new_result.k_value);
    m_k_value      = new TextInput(top_panel, k_str, "", "", wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    // Factor K
    flex_sizer->Add(k_title);
    flex_sizer->Add(m_k_value);

    panel_sizer->Add(flex_sizer);

    panel_sizer->AddSpacer(FromDIP(25));

    auto dlg_btns = new DialogButtons(top_panel, {"OK", "Cancel"});
    dlg_btns->GetOK()->Bind(wxEVT_BUTTON, &NewCalibrationHistoryDialog::on_ok, this);
    dlg_btns->GetCANCEL()->Bind(wxEVT_BUTTON, &NewCalibrationHistoryDialog::on_cancel, this);
    panel_sizer->Add(dlg_btns, 0, wxEXPAND, 0);

    main_sizer->Add(top_panel, 1, wxEXPAND | wxALL, FromDIP(20));

    update_default_slot();
    SetSizerAndFit(main_sizer);
    Layout();
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);
}

int NewCalibrationHistoryDialog::get_extruder_id(int extruder_index)
{
    if (!curr_obj)
        return INVALID_EXTRUDER_ID;
    if (!curr_obj->is_multi_extruders())
        return MAIN_EXTRUDER_ID;
    if (extruder_index < 0)
        return INVALID_EXTRUDER_ID;
    if (curr_obj->GetExtderSystem()->GetTotalExtderCount() == 2) {
        const int device_tool = curr_obj->device_tool_for_display_index(extruder_index);
        if (device_tool < 0) {
            BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                       << " unresolved device tool for extruder display index " << extruder_index;
            return INVALID_EXTRUDER_ID;
        }
        return device_tool;
    }
    // With more than two tools the picker lists them in tool order (MachineObject::tool_picker_names).
    return extruder_index < curr_obj->GetExtderSystem()->GetTotalExtderCount() ? extruder_index : INVALID_EXTRUDER_ID;
}

void NewCalibrationHistoryDialog::build_slot_choices()
{
    m_slot_choices.clear();
    if (!curr_obj)
        return;

    auto parse_id = [](const std::string &text, int &id) {
        try { id = std::stoi(text); return true; } catch (...) { return false; }
    };

    // Box units: every lane that holds a spool, named by its (ams_id, slot_id) pair.
    if (auto fila = curr_obj->GetFilaSystem()) {
        for (const auto &[ams_id_str, unit] : fila->GetAmsList()) {
            if (!unit)
                continue;
            int ams_id = 0;
            if (!parse_id(ams_id_str, ams_id))
                continue;
            const std::set<int> &tools = unit->GetBindedExtruderSet();
            for (const auto &[slot_id_str, tray] : unit->GetTrays()) {
                if (!tray || !tray->has_spool())
                    continue;
                int slot_id = 0;
                if (!parse_id(slot_id_str, slot_id))
                    continue;
                const int tool = tools.empty() ? unit->GetExtruderId() : *tools.begin();
                m_slot_choices.push_back({ams_id, slot_id, opcp_slot_key(ams_id, slot_id), tool, tray->setting_id});
            }
        }
    }

    // External spool holders: one per tool, named by its own id, filed as (255 - extruder, 0).
    for (std::size_t index = 0; index < curr_obj->vt_slot.size(); ++index) {
        const DevAmsTray &holder = curr_obj->vt_slot[index];
        if (holder.is_slot_placeholder)
            continue;
        int ams_id = 0;
        if (!parse_id(holder.id, ams_id))
            continue;
        m_slot_choices.push_back({ams_id, 0, ams_id, static_cast<int>(index), holder.setting_id});
    }
}

void NewCalibrationHistoryDialog::update_default_slot()
{
    if (!m_comboBox_slot || m_slot_choices.empty())
        return;

    const int tool = m_comboBox_extruder ? get_extruder_id(m_comboBox_extruder->GetSelection()) : MAIN_EXTRUDER_ID;
    std::string filament_id;
    if (const auto filament_item = map_filament_items.find(into_u8(m_comboBox_filament->GetValue())); filament_item != map_filament_items.end())
        filament_id = filament_item->second.filament_id;

    int preferred     = -1;
    int first_on_tool = -1;
    for (int index = 0; index < static_cast<int>(m_slot_choices.size()); ++index) {
        const SlotChoice &choice = m_slot_choices[index];
        if (tool >= 0 && choice.tool != tool)
            continue;
        if (first_on_tool < 0)
            first_on_tool = index;
        if (!filament_id.empty() && choice.filament_id == filament_id) {
            preferred = index;
            break;
        }
    }
    m_comboBox_slot->SetSelection(preferred >= 0 ? preferred : (first_on_tool >= 0 ? first_on_tool : 0));
}

int NewCalibrationHistoryDialog::get_nozzle_combo_id_code() const
{
    if (!m_comboBox_nozzle_id)
        return -1;

    auto sel = m_comboBox_nozzle_id->GetSelection();
    if (sel != wxNOT_FOUND && m_comboBox_nozzle_id->GetClientData(sel))
        return *(reinterpret_cast<int*>(m_comboBox_nozzle_id->GetClientData(sel)));

    return -1;
}

void NewCalibrationHistoryDialog::on_select_nozzle_pos(wxCommandEvent &event)
{
    // Mirror the picked hotend's flow onto the nozzle-type combo.
    if (!curr_obj || !m_comboBox_nozzle_id || !m_comboBox_nozzle_type || !curr_obj->GetNozzleSystem())
        return;

    int pos = get_nozzle_combo_id_code();
    if (pos < 0)
        return;

    DevNozzle nozzle = curr_obj->GetNozzleSystem()->GetNozzleByIdCode(pos);
    if (nozzle.IsNormal()) {
        NozzleVolumeType volume_type = DevNozzle::ToNozzleVolumeType(nozzle.GetNozzleFlowType());
        for (unsigned int i = 0; i < m_comboBox_nozzle_type->GetCount(); ++i)
            if (NozzleVolumeType(intptr_t(m_comboBox_nozzle_type->GetClientData(i))) == volume_type)
                m_comboBox_nozzle_type->SetSelection(i);
    }
}

void NewCalibrationHistoryDialog::on_select_tool(wxCommandEvent &event)
{
    // The entry is filed under the nozzle the picked tool holds, as its hnow names it in device.nozzle,
    // so that nozzle's flow and diameter are filled in; the user may still change them.
    event.Skip();
    update_default_slot();
    const int tool = get_extruder_id(m_comboBox_extruder->GetSelection());
    if (!curr_obj || tool < 0 || !curr_obj->GetNozzleSystem())
        return;
    const DevNozzle nozzle = curr_obj->GetNozzleSystem()->GetExtNozzle(tool);
    if (nozzle.IsEmpty())
        return;
    if (m_comboBox_nozzle_type) {
        const NozzleVolumeType volume_type = DevNozzle::ToNozzleVolumeType(nozzle.GetNozzleFlowType());
        for (unsigned int i = 0; i < m_comboBox_nozzle_type->GetCount(); ++i)
            if (NozzleVolumeType(intptr_t(m_comboBox_nozzle_type->GetClientData(i))) == volume_type)
                m_comboBox_nozzle_type->SetSelection(i);
    }
    // The diameters are listed as the constructor formats them.
    const int diameter = m_comboBox_nozzle_diameter->FindString(wxString::Format("%1.1f mm", nozzle.GetNozzleDiameter()));
    if (diameter != wxNOT_FOUND)
        m_comboBox_nozzle_diameter->SetSelection(diameter);
}

void NewCalibrationHistoryDialog::on_ok(wxCommandEvent &event)
{
    wxString name = m_name_value->GetTextCtrl()->GetValue();
    if (!CalibUtils::validate_input_name(name))
        return;

    float k = 0.0f;
    if (!CalibUtils::validate_input_k_value(m_k_value->GetTextCtrl()->GetValue(), &k)) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L("Please input a valid value (K in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }
    wxString k_str = wxString::Format("%.3f", k);
    m_k_value->GetTextCtrl()->SetValue(k_str);

    double   nozzle_value     = 0.0;
    wxString nozzle_value_str = m_comboBox_nozzle_diameter->GetValue();
    nozzle_value_str.ToDouble(&nozzle_value);

    const auto filament_item = map_filament_items.find(into_u8(m_comboBox_filament->GetValue()));
    if (filament_item == map_filament_items.end()) {
        MessageDialog msg_dlg(nullptr, _L("The filament must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    if (curr_obj->is_multi_extruders()) {
        std::string extruder_name = m_comboBox_extruder->GetValue().ToStdString();
        if (extruder_name.empty()) {
            MessageDialog msg_dlg(nullptr, _L("The extruder must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
        m_new_result.extruder_id        = get_extruder_id(m_comboBox_extruder->GetSelection());
        if (m_new_result.extruder_id < 0) {
            // TRN: Warning when the chosen extruder cannot be resolved to a device tool.
            MessageDialog msg_dlg(nullptr, _L("The selected extruder is not available for this printer."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
    }

    if (support_nozzle_volume(curr_obj)) {
        std::string nozzle_name = m_comboBox_nozzle_type->GetValue().ToStdString();
        if (nozzle_name.empty()) {
            MessageDialog msg_dlg(nullptr, _L("The nozzle must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
        m_new_result.nozzle_volume_type = NozzleVolumeType(intptr_t(m_comboBox_nozzle_type->GetClientData(m_comboBox_nozzle_type->GetSelection())));
    } else if (!curr_obj->tool_picker_names().empty() && curr_obj->GetNozzleSystem()) {
        // Without a flow to pick, the entry is filed under the flow of the nozzle the picked tool holds.
        const DevNozzle nozzle = curr_obj->GetNozzleSystem()->GetExtNozzle(m_new_result.extruder_id);
        if (!nozzle.IsEmpty())
            m_new_result.nozzle_volume_type = DevNozzle::ToNozzleVolumeType(nozzle.GetNozzleFlowType());
    }

    m_new_result.name = name.ToUTF8().data();
    m_new_result.k_value  = k;
    m_new_result.tray_id = -1;
    m_new_result.cali_idx = -1;
    // An entry is filed under the slot pair the printer keys its table by, never the default
    // (0, 0): an external holder is (255 - extruder, 0), a box lane its own pair.
    if (curr_obj) {
        const int selection = m_comboBox_slot ? m_comboBox_slot->GetSelection() : wxNOT_FOUND;
        if (selection == wxNOT_FOUND || selection >= static_cast<int>(m_slot_choices.size())) {
            MessageDialog msg_dlg(nullptr, _L("No filament slot is available for this printer."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
        const SlotChoice &choice = m_slot_choices[selection];
        m_new_result.ams_id  = choice.ams_id;
        m_new_result.slot_id = choice.slot_id;
        m_new_result.tray_id = choice.tray_id;
    }

    m_new_result.nozzle_diameter = nozzle_value;
    m_new_result.filament_id = filament_item->second.filament_id;
    m_new_result.setting_id = filament_item->second.setting_id;
    m_new_result.nozzle_pos_id = get_nozzle_combo_id_code();
    if (m_new_result.nozzle_pos_id >= 0)
        m_new_result.nozzle_sn = curr_obj->GetNozzleSystem()->GetNozzleByIdCode(m_new_result.nozzle_pos_id).GetSerialNumber();

    // Check for duplicate names from history
    {
        auto iter = std::find_if(m_history_results.begin(), m_history_results.end(), [this](const PACalibResult &item) {
            bool has_same_name = item.name == m_new_result.name && item.filament_id == m_new_result.filament_id;
            if (curr_obj && curr_obj->is_multi_extruders()) {
                has_same_name &= (item.extruder_id == m_new_result.extruder_id);
            }
            if (support_nozzle_volume(curr_obj)) {
                has_same_name &= (item.nozzle_volume_type == m_new_result.nozzle_volume_type);
            }
            return has_same_name;
        });

        if (iter != m_history_results.end()) {

            wxString duplicate_name_info = wxString::Format(_L("There is already a previous calibration result with the same name: %s. Only one result with a name is saved. Are you sure you want to overwrite the previous result\?"), m_new_result.name);

            duplicate_name_info = wxString::Format(_L("Within the same extruder, the name(%s) must be unique when the filament type, nozzle diameter, and nozzle flow are the same.\n"
                                                      "Are you sure you want to override the historical result?"), m_new_result.name);

            MessageDialog msg_dlg(nullptr, duplicate_name_info, wxEmptyString, wxICON_WARNING | wxYES_NO);
            if (msg_dlg.ShowModal() != wxID_YES)
                return;
        }
    }

    CalibUtils::set_PA_calib_result({m_new_result}, true);

    EndModal(wxID_OK);
}

void NewCalibrationHistoryDialog::on_cancel(wxCommandEvent &event)
{
    EndModal(wxID_CANCEL);
}

} // namespace GUI
} // namespace Slic3r
