#include "AMSMaterialsSetting.hpp"
#include "ColorPickerDialog.hpp"
#include "FilamentBitmapUtils.hpp"
#include "libslic3r/Color.hpp"
#include <optional>
#include <variant>
#include <cstdint>
#include "ExtrusionCalibration.hpp"
#include "MsgDialog.hpp"
#include "GUI_App.hpp"
#include "Operations/PrinterOps.hpp"
#include "GUI.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "I18N.hpp"
#include <algorithm>
#include <boost/log/trivial.hpp>
#include <slic3r/GUI/DeviceManager.hpp>
#include <string>
#include <sstream>
#include <ios>
#include <iomanip>
#include <wx/anybutton.h>
#include <wx/app.h>
#include <wx/checklst.h>
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/DropDown.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include <utility>
#include "slic3r/GUI/wxExtensions.hpp"
#include <cstdlib>
#include <cstdio>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "libslic3r/calib.hpp"
#include "libslic3r/Config.hpp"
#include <vector>
#include <unordered_map>
#include <wx/arrstr.h>
#include <set>
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include <cstddef>
#include <climits>
#include "libslic3r/PrintConfig.hpp"
#include <cmath>
#include "slic3r/GUI/Widgets/PopupWindow.hpp"
#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <wx/colour.h>
#include <wx/brush.h>
#include <wx/pen.h>
#include <wx/window.h>
#include <wx/dcgraph.h>
#include <wx/graphics.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/toplevel.h>
#include <wx/panel.h>
#include <wx/textctrl.h>
#include <wx/string.h>
#include <wx/utils.h>
#include <wx/valtext.h>
#include <wx/sizer.h>
#include <wx/peninfobase.h>
#include "CalibUtils.hpp"
#include "../Utils/ColorSpaceConvert.hpp"
#include "EncodedFilament.hpp"
#include "Widgets/StateHandler.hpp"


#include "DeviceCore/DevConfig.h"
#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/DevFilaBlackList.h"
#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevFilaSwitch.h"
#include "DeviceCore/DevNozzleSystem.h" // DevNozzle / GetNozzleByPosId / GetNozzleRack
#include "DeviceCore/DevNozzleRack.h"   // DevNozzleRack::IsSupported (rack gating)

#define FILAMENT_MAX_TEMP       300
#define FILAMENT_MIN_TEMP       120

namespace Slic3r { namespace GUI {

wxDEFINE_EVENT(EVT_SELECTED_COLOR, wxCommandEvent);

namespace {

class CustomColorSwatch final : public StaticBox
{
public:
    CustomColorSwatch(wxWindow* parent, const std::vector<wxColour>& colors, const int& ctype)
        : StaticBox(parent), m_colors(colors), m_ctype(ctype) {}

private:
    void doRender(wxDC& dc) override
    {
        if (m_colors.empty() || (m_colors.size() == 1 && m_colors.front().Alpha() == 255)) {
            StaticBox::doRender(dc);
            return;
        }
        // Clear the corners and previous paint before drawing colors over their transparency pattern.
        dc.SetBackground(wxBrush(GetBackgroundColour()));
        dc.Clear();
        const wxRect rect = GetClientRect();
        const double corner_radius = std::max(0.0, radius - border_width);
        draw_rounded_filament_swatch(dc, rect, m_colors, m_ctype == 0, corner_radius);
        dc.SetPen(wxPen(border_color.colorForStates(state_handler.states()), border_width, border_style));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRoundedRectangle(rect, corner_radius);
    }

    const std::vector<wxColour>& m_colors;
    const int& m_ctype;
};

// Names a control of the colour picker as automation lists and finds it. The name is also set as its label,
// which Windows would otherwise show as the name the window was created with.
void set_automation_name(wxWindow* window, const wxString& name)
{
    window->SetName(name);
    window->SetLabel(name);
}

// A swatch is named by its colours, each "#RRGGBB" ("#RRGGBBAA" when not opaque), a multi-colour one's
// joined by " + ".
void set_swatch_automation_name(wxWindow* swatch, const std::vector<wxColour>& colors)
{
    wxString name;
    for (const wxColour& color : colors) {
        if (!name.empty())
            name += " + ";
        name += color.GetAsString(wxC2S_HTML_SYNTAX);
    }
    set_automation_name(swatch, name);
}

} // namespace

static std::string float_to_string_with_precision(float value, int precision = 3)
{
    if (value < 0)
        return std::string();

    std::stringstream stream;
    stream << std::fixed << std::setprecision(precision) << value;
    return stream.str();
}

static std::string colour_to_ams_string(const wxColour& color)
{
    char col_buf[10];
    sprintf(col_buf, "%02X%02X%02X%02X", (int)color.Red(), (int)color.Green(), (int)color.Blue(), (int)color.Alpha());
    return col_buf;
}

static std::vector<ColorPickerPopup::ColorItem> collect_ams_color_items(DevFilaSystem* fila_system)
{
    std::vector<ColorPickerPopup::ColorItem> items;
    if (!fila_system) return items;

    for (const auto& ams_pair : fila_system->GetAmsList()) {
        DevAms* ams = ams_pair.second;
        if (!ams) continue;

        for (const auto& tray_pair : ams->GetTrays()) {
            DevAmsTray* tray = tray_pair.second;
            if (!tray || !tray->is_tray_info_ready()) continue;

            ColorPickerPopup::ColorItem item;
            for (const std::string& col : tray->cols) {
                item.colors.emplace_back(DevAmsTray::decode_color(col));
            }
            if (item.colors.empty() && !tray->color.empty()) {
                item.colors.emplace_back(DevAmsTray::decode_color(tray->color));
            }
            if (item.colors.empty()) continue;

            item.ctype = item.colors.size() > 1 ? tray->ctype : 2;
            items.emplace_back(std::move(item));
        }
    }

    return items;
}

static std::vector<ColorPickerPopup::ColorItem> collect_preset_color_items(const std::string& filament_id)
{
    std::vector<ColorPickerPopup::ColorItem> items;
    if (filament_id.empty()) return items;

    auto* clr_query = GUI::wxGetApp().get_filament_color_code_query();
    if (!clr_query) return items;

    auto* agent = wxGetApp().getAgent();
    const std::string catalog_id = agent ? agent->from_orca_filament_id(filament_id) : filament_id;
    FilamentColorCodes* color_codes = clr_query->GetFilaInfoMap(wxString::FromUTF8(catalog_id));
    if (!color_codes || !color_codes->GetFilamentColor2CodeMap()) return items;

    std::set<std::string> seen;
    for (const auto& color_pair : *color_codes->GetFilamentColor2CodeMap()) {
        const FilamentColor& fila_color = color_pair.first;
        FilamentColorCode* color_code = color_pair.second;
        if (!color_code || fila_color.GetColors().empty()) continue;

        ColorPickerPopup::ColorItem item;
        item.ctype = fila_color.ColorCount() < 2 ? 2 :
            (fila_color.m_color_type == FilamentColor::ColorType::GRADIENT_CLR ? 0 : 1);
        item.name = color_code->GetFilaColorName();

        std::string key = std::to_string(item.ctype);
        for (const wxColour& color : fila_color.GetColors()) {
            item.colors.emplace_back(color);
            char rgba[9];
            std::snprintf(rgba, sizeof(rgba), "%02X%02X%02X%02X",
                static_cast<unsigned>(color.Red()), static_cast<unsigned>(color.Green()),
                static_cast<unsigned>(color.Blue()), static_cast<unsigned>(color.Alpha()));
            key += "|" + std::string(rgba);
        }

        if (item.colors.empty() || !seen.insert(key).second) continue;
        items.emplace_back(std::move(item));
    }

    return items;
}

AMSMaterialsSetting::AMSMaterialsSetting(wxWindow *parent, wxWindowID id)
    : DPIDialog(parent, id, _L("AMS Materials Setting"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    , m_color_picker_popup(ColorPickerPopup(this))
{
    create();
    wxGetApp().UpdateDlgDarkUI(this);
}

void AMSMaterialsSetting::create()
{
    SetBackgroundColour(*wxWHITE);
    wxBoxSizer *m_sizer_main = new wxBoxSizer(wxVERTICAL);

    m_panel_normal = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    create_panel_normal(m_panel_normal);
    m_panel_kn = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    create_panel_kn(m_panel_kn);

    wxBoxSizer *m_sizer_button = new wxBoxSizer(wxHORIZONTAL);

    m_sizer_button->Add(0, 0, 1, wxEXPAND, 0);

    // Orca: link to the Orca Slicer pressure-advance wiki (region-agnostic).
    m_wiki_ctrl = new Button(this, "", "toolbar_wiki", 0, 15);
    auto wiki_url = "https://www.orcaslicer.com/wiki/pressure_advance_calib";
    m_wiki_ctrl->SetToolTip(_L("Wiki Guide") + "\n" + wiki_url);
    m_wiki_ctrl->SetStyle(ButtonStyle::Confirm, ButtonType::Circle);
    m_wiki_ctrl->SetCanFocus(false);
    m_wiki_ctrl->Bind(wxEVT_LEFT_DOWN, ([wiki_url](auto& e) {wxLaunchDefaultBrowser(wiki_url);}));

    m_button_confirm = new Button(this, _L("Confirm"));
    m_button_confirm->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_button_confirm->Bind(wxEVT_BUTTON, &AMSMaterialsSetting::on_select_ok, this);

    m_button_reset = new Button(this, _L("Reset"));
    m_button_reset->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_button_reset->Bind(wxEVT_BUTTON, &AMSMaterialsSetting::on_select_reset, this);

    m_button_close = new Button(this, _L("Close"));
    m_button_close->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_button_close->Bind(wxEVT_BUTTON, &AMSMaterialsSetting::on_select_close, this);

    m_sizer_button->Add(m_wiki_ctrl, 0, wxALIGN_CENTER | wxRIGHT, FromDIP(10));
    m_sizer_button->Add(m_button_reset  , 0, wxALIGN_CENTER | wxRIGHT, FromDIP(20));
    m_sizer_button->AddStretchSpacer();
    m_sizer_button->Add(m_button_confirm, 0, wxALIGN_CENTER | wxRIGHT, FromDIP(10));
    m_sizer_button->Add(m_button_close  , 0, wxALIGN_CENTER, 0);

    m_sizer_main->Add(m_panel_normal, 0, wxALL, FromDIP(2));

    m_sizer_main->Add(m_panel_kn, 0, wxALL, FromDIP(2));

    m_sizer_main->Add(m_sizer_button, 0, wxEXPAND | wxALL, FromDIP(20));

    SetSizer(m_sizer_main);
    Layout();
    Fit();

    m_input_nozzle_min->GetTextCtrl()->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent& e) {
        warning_text->Hide();
        Layout();
        Fit();
        e.Skip();
        });
    m_input_nozzle_min->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent& e) {
        input_min_finish();
        e.Skip();
        });
    m_input_nozzle_min->GetTextCtrl()->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
        input_min_finish();
        e.Skip();
        });

    m_input_nozzle_max->GetTextCtrl()->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent& e) {
        warning_text->Hide();
        Layout();
        Fit();
        e.Skip();
        });
    m_input_nozzle_max->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent& e) {
        input_max_finish();
        e.Skip();
        });
    m_input_nozzle_max->GetTextCtrl()->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
        input_max_finish();
        e.Skip();
        });

    //Bind(wxEVT_PAINT, &AMSMaterialsSetting::paintEvent, this); // no need to draw border since its a regular window
    Bind(EVT_SELECTED_COLOR, &AMSMaterialsSetting::on_picker_color, this);
    m_comboBox_filament->Connect(wxEVT_COMMAND_COMBOBOX_SELECTED, wxCommandEventHandler(AMSMaterialsSetting::on_select_filament), NULL, this);
    m_comboBox_filament->Bind(EVT_DROPDOWN_ITEM_ACTION, &AMSMaterialsSetting::on_toggle_favorite_filament, this);

    // Favorites toggled in the open list are regrouped just before it opens again, so rows never move
    // under the cursor. These handlers run ahead of ComboBox's own, which then measure and show the
    // rebuilt rows; wxEVT_COMBOBOX_DROPDOWN would be too late, as ComboBox sends it after showing the list.
    auto regroup_favorites = [this]() {
        if (!m_favorites_regroup || m_comboBox_filament->is_drop_down())
            return;
        const FilamentInfos* info        = selected_filament_info();
        const std::string    filament_id = info ? info->filament_id : std::string();
        rebuild_filament_dropdown_items(filament_id);
    };
    m_comboBox_filament->Bind(wxEVT_LEFT_DOWN, [regroup_favorites](wxMouseEvent& e) { regroup_favorites(); e.Skip(); });
    m_comboBox_filament->Bind(wxEVT_LEFT_DCLICK, [regroup_favorites](wxMouseEvent& e) { regroup_favorites(); e.Skip(); });
    m_comboBox_filament->Bind(wxEVT_KEY_DOWN, [regroup_favorites](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_RETURN || e.GetKeyCode() == WXK_SPACE) // the keys that open the list
            regroup_favorites();
        e.Skip();
    });

    m_comboBox_cali_result->Connect(wxEVT_COMMAND_COMBOBOX_SELECTED, wxCommandEventHandler(AMSMaterialsSetting::on_select_cali_result), NULL, this);
}

void AMSMaterialsSetting::create_panel_normal(wxWindow* parent)
{
    parent->SetBackgroundColour(*wxWHITE);

    auto sizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* m_sizer_filament = new wxBoxSizer(wxHORIZONTAL);

    m_title_filament = new wxStaticText(parent, wxID_ANY, _L("Filament"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    m_title_filament->SetFont(::Label::Body_14);
    m_title_filament->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_filament->Wrap(-1);
    m_sizer_filament->Add(m_title_filament, 0, wxALIGN_CENTER, 0);

    m_sizer_filament->Add(0, 0, 0, wxEXPAND, 0);

    m_comboBox_filament = new ::ComboBox(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, AMS_MATERIALS_SETTING_COMBOX_WIDTH, 0, nullptr, wxCB_READONLY);
    m_star_filled = ScalableBitmap(this, "score_star_light", 16);
    m_star_empty  = ScalableBitmap(this, "score_star_outline", 16);

    m_sizer_filament->Add(m_comboBox_filament, 1, wxALIGN_CENTER, 0);

    // make the style the same with disable m_input_k_val, FIXME
    m_readonly_filament = new TextInput(parent, wxEmptyString, "", "", wxDefaultPosition, AMS_MATERIALS_SETTING_COMBOX_WIDTH, wxTE_CENTRE | wxTE_PROCESS_ENTER);
    m_readonly_filament->SetBorderColor(StateColor(std::make_pair(0xDBDBDB, (int)StateColor::Focused), std::make_pair(0x009688, (int)StateColor::Hovered),
        std::make_pair(0xDBDBDB, (int)StateColor::Normal)));
    m_readonly_filament->SetFont(::Label::Body_14);
    m_readonly_filament->SetLabelColor(AMS_MATERIALS_SETTING_GREY800);
    m_readonly_filament->GetTextCtrl()->Bind(wxEVT_SET_FOCUS, [](auto& e) {});
    m_readonly_filament->GetTextCtrl()->Hide();
    m_readonly_filament->Disable();
    m_sizer_filament->Add(m_readonly_filament, 1, wxALIGN_CENTER, 0);
    m_readonly_filament->Hide();

    wxBoxSizer* m_sizer_colour = new wxBoxSizer(wxHORIZONTAL);

    m_title_colour = new wxStaticText(parent, wxID_ANY, _L("Color"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    m_title_colour->SetFont(::Label::Body_14);
    m_title_colour->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_colour->Wrap(-1);
    m_sizer_colour->Add(m_title_colour, 0, wxALIGN_CENTER, 0);

    m_sizer_colour->Add(0, 0, 0, wxEXPAND, 0);

    m_clr_picker = new ColorPicker(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize);
    m_clr_picker->set_show_full(true);
    m_clr_picker->SetBackgroundColour(*wxWHITE);


    m_clr_picker->Bind(wxEVT_LEFT_DOWN, &AMSMaterialsSetting::on_clr_picker, this);
    m_sizer_colour->Add(m_clr_picker, 0, 0, 0);
    m_clr_name = new Label(parent, wxEmptyString);
    m_clr_name->SetForegroundColour(*wxBLACK);
    m_clr_name->SetBackgroundColour(*wxWHITE);
    m_clr_name->SetFont(Label::Body_14);
    m_sizer_colour->Add(m_clr_name, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(10));

    wxBoxSizer* m_sizer_temperature = new wxBoxSizer(wxHORIZONTAL);
    m_title_temperature = new wxStaticText(parent, wxID_ANY, _L("Nozzle\nTemperature"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    m_title_temperature->SetFont(::Label::Body_14);
    m_title_temperature->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_temperature->Wrap(-1);
    m_sizer_temperature->Add(m_title_temperature, 0, wxALIGN_CENTER, 0);

    wxBoxSizer* sizer_other = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer* sizer_tempinput = new wxBoxSizer(wxHORIZONTAL);

    auto celcius_side_label = _L(u8"\u2103" /* °C  */); //degrees Celsius, CIS languages need translation
    m_input_nozzle_max = new ::TextInput(parent, wxEmptyString, celcius_side_label, wxEmptyString, wxDefaultPosition, AMS_MATERIALS_SETTING_INPUT_SIZE, wxTE_PROCESS_ENTER);
    m_input_nozzle_min = new ::TextInput(parent, wxEmptyString, celcius_side_label, wxEmptyString, wxDefaultPosition, AMS_MATERIALS_SETTING_INPUT_SIZE, wxTE_PROCESS_ENTER);
    m_input_nozzle_max->Enable(false);
    m_input_nozzle_min->Enable(false);

    m_input_nozzle_max->GetTextCtrl()->SetValidator(wxTextValidator(wxFILTER_NUMERIC));
    m_input_nozzle_max->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
    m_input_nozzle_min->GetTextCtrl()->SetValidator(wxTextValidator(wxFILTER_NUMERIC));
    m_input_nozzle_min->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));

    //degree            = new ScalableBitmap(parent, "degree", 16);
    //bitmap_max_degree = new wxStaticBitmap(parent, -1, degree->bmp(), wxDefaultPosition, wxDefaultSize);
    //bitmap_min_degree = new wxStaticBitmap(parent, -1, degree->bmp(), wxDefaultPosition, wxDefaultSize);

    sizer_tempinput->Add(m_input_nozzle_max, 1, wxEXPAND);
    //sizer_tempinput->Add(bitmap_min_degree, 0, wxALIGN_CENTER, 0);
    sizer_tempinput->Add(FromDIP(10), 0, 0, 0);
    sizer_tempinput->Add(m_input_nozzle_min, 1, wxEXPAND);
    //sizer_tempinput->Add(bitmap_max_degree, 0, wxALIGN_CENTER, 0);

    wxBoxSizer* sizer_temp_txt = new wxBoxSizer(wxHORIZONTAL);
    auto m_title_max = new wxStaticText(parent, wxID_ANY, _L("max"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_INPUT_SIZE.x, -1));
    m_title_max->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_max->SetFont(::Label::Body_13);
    auto m_title_min = new wxStaticText(parent, wxID_ANY, _L("min"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_INPUT_SIZE.x, -1));
    m_title_min->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_min->SetFont(::Label::Body_13);
    sizer_temp_txt->Add(m_title_max, 1, wxEXPAND);
    sizer_temp_txt->Add(FromDIP(10), 0, 0, 0);
    sizer_temp_txt->Add(m_title_min, 1, wxEXPAND);


    sizer_other->Add(sizer_temp_txt, 0, wxALIGN_CENTER, 0);
    sizer_other->Add(sizer_tempinput, 0, wxALIGN_CENTER, 0);

    m_sizer_temperature->Add(sizer_other, 0, wxALL | wxALIGN_CENTER, 0);
    m_sizer_temperature->AddStretchSpacer();

    wxString warning_string = wxString::FromUTF8(
        (boost::format(_u8L("The input value should be greater than %1% and less than %2%")) % FILAMENT_MIN_TEMP % FILAMENT_MAX_TEMP).str());
    warning_text = new wxStaticText(parent, wxID_ANY, warning_string, wxDefaultPosition, wxDefaultSize, 0);
    warning_text->SetFont(::Label::Body_13);
    warning_text->SetForegroundColour(wxColour(255, 111, 0));

    warning_text->Wrap(AMS_MATERIALS_SETTING_BODY_WIDTH);
    warning_text->SetMinSize(wxSize(AMS_MATERIALS_SETTING_BODY_WIDTH, -1));
    warning_text->Hide();

    m_panel_SN = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    wxBoxSizer* m_sizer_SN = new wxBoxSizer(wxVERTICAL);
    m_sizer_SN->AddSpacer(FromDIP(16));

    wxBoxSizer* m_sizer_SN_inside = new wxBoxSizer(wxHORIZONTAL);

    auto m_title_SN = new wxStaticText(m_panel_SN, wxID_ANY, _L("SN"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    m_title_SN->SetFont(::Label::Body_14);
    m_title_SN->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_SN->Wrap(-1);
    m_sizer_SN_inside->Add(m_title_SN, 0, wxALIGN_CENTER, 0);

    m_sizer_SN_inside->Add(0, 0, 0, wxEXPAND, 0);

    m_sn_number = new wxStaticText(m_panel_SN, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize);
    m_sn_number->SetForegroundColour(*wxBLACK);
    m_sizer_SN_inside->Add(m_sn_number, 0, wxALIGN_CENTER, 0);
    m_sizer_SN->Add(m_sizer_SN_inside);

    m_panel_SN->SetSizer(m_sizer_SN);
    m_panel_SN->Layout();
    m_panel_SN->Fit();

    wxBoxSizer* m_tip_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_tip_readonly = new Label(parent, "");
    m_tip_readonly->SetForegroundColour(*wxBLACK);
    m_tip_readonly->SetBackgroundColour(*wxWHITE);
    m_tip_readonly->SetMinSize(wxSize(FromDIP(380), -1));
    m_tip_readonly->SetMaxSize(wxSize(FromDIP(380), -1));
    m_tip_readonly->Hide();
    m_tip_sizer->Add(m_tip_readonly, 0, wxALIGN_CENTER | wxRIGHT, FromDIP(20));

    sizer->Add(0, 0, 0, wxTOP, FromDIP(16));
    sizer->Add(m_sizer_filament, 0, wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(16));
    sizer->Add(m_sizer_colour, 0, wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(16));
    sizer->Add(m_sizer_temperature, 0, wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(5));
    sizer->Add(warning_text, 0, wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(m_panel_SN, 0, wxLEFT, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(24));
    sizer->Add(m_tip_sizer, 0, wxLEFT, FromDIP(20));
    parent->SetSizer(sizer);
}

void AMSMaterialsSetting::create_panel_kn(wxWindow* parent)
{
    parent->SetBackgroundColour(*wxWHITE);

    auto sizer = new wxBoxSizer(wxVERTICAL);
    auto cali_title_sizer = new wxBoxSizer(wxVERTICAL);
    // title
    m_ratio_text   = new wxStaticText(parent, wxID_ANY, _L("Factors of Flow Dynamics Calibration"));
    m_ratio_text->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_ratio_text->SetFont(Label::Head_14);

    cali_title_sizer->Add(m_ratio_text, 0, wxALIGN_CENTER_VERTICAL);

    wxBoxSizer *m_sizer_cali_resutl = new wxBoxSizer(wxHORIZONTAL);
    // pa profile
    m_title_pa_profile = new wxStaticText(parent, wxID_ANY, _L("PA Profile"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    //m_title_pa_profile->SetMinSize(wxSize(FromDIP(80), -1));
    //m_title_pa_profile->SetMaxSize(wxSize(FromDIP(80), -1));
    m_title_pa_profile->SetFont(::Label::Body_14);
    m_title_pa_profile->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_title_pa_profile->Wrap(-1);
    m_sizer_cali_resutl->Add(m_title_pa_profile, 0, wxALIGN_CENTER, 0);
    m_sizer_cali_resutl->Add(0, 0, 0, wxEXPAND, 0);

    m_comboBox_cali_result = new ::ComboBox(parent, wxID_ANY, wxEmptyString, wxDefaultPosition, AMS_MATERIALS_SETTING_COMBOX_WIDTH, 0, nullptr, wxCB_READONLY);
    m_sizer_cali_resutl->Add(m_comboBox_cali_result, 1, wxALIGN_CENTER, 0);

    auto kn_val_sizer = new wxFlexGridSizer(0, 2, 0, 0);
    kn_val_sizer->SetFlexibleDirection(wxBOTH);
    kn_val_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);
    kn_val_sizer->AddGrowableCol(1);

    // k params input
    m_k_param = new wxStaticText(parent, wxID_ANY, _L("Factor K"), wxDefaultPosition, wxSize(AMS_MATERIALS_SETTING_LABEL_WIDTH, -1), 0);
    //m_k_param->SetMinSize(wxSize(FromDIP(80), -1));
    //m_k_param->SetMaxSize(wxSize(FromDIP(80), -1));
    m_k_param->SetFont(::Label::Body_14);
    m_k_param->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_k_param->Wrap(-1);
    kn_val_sizer->Add(m_k_param, 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(0));

    m_input_k_val = new TextInput(parent, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_CENTRE | wxTE_PROCESS_ENTER);
    m_input_k_val->SetMinSize(AMS_MATERIALS_SETTING_COMBOX_WIDTH);
    m_input_k_val->SetMaxSize(AMS_MATERIALS_SETTING_COMBOX_WIDTH);
    m_input_k_val->GetTextCtrl()->SetValidator(wxTextValidator(wxFILTER_NUMERIC));
    kn_val_sizer->Add(m_input_k_val, 0, wxALL | wxEXPAND | wxALIGN_CENTER_VERTICAL, FromDIP(0));

    // n params input
    wxBoxSizer* n_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_n_param = new wxStaticText(parent, wxID_ANY, _L("Factor N"), wxDefaultPosition, wxDefaultSize, 0);
    m_n_param->SetFont(::Label::Body_14);
    m_n_param->SetForegroundColour(AMS_MATERIALS_SETTING_GREY800);
    m_n_param->Wrap(-1);
    kn_val_sizer->Add(m_n_param, 1, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(5));
    m_input_n_val = new TextInput(parent, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_CENTRE | wxTE_PROCESS_ENTER);
    m_input_n_val->GetTextCtrl()->SetValidator(wxTextValidator(wxFILTER_NUMERIC));
    kn_val_sizer->Add(m_input_n_val, 0, wxALL | wxEXPAND | wxALIGN_CENTER_VERTICAL, FromDIP(5));
    m_n_param->Hide();
    m_input_n_val->Hide();

    sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    sizer->Add(cali_title_sizer, 0, wxLEFT | wxRIGHT | wxEXPAND, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(12));
    sizer->Add(m_sizer_cali_resutl, 0, wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    sizer->Add(kn_val_sizer, 0, wxLEFT | wxRIGHT | wxEXPAND, FromDIP(20));
    sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    parent->SetSizer(sizer);
}

void AMSMaterialsSetting::paintEvent(wxPaintEvent &evt)
{
    auto      size = GetSize();
    wxPaintDC dc(this);
    dc.SetPen(wxPen(StateColor::darkModeColorFor(wxColour("#000000")), 1, wxPENSTYLE_SOLID));
    dc.SetBrush(wxBrush(*wxTRANSPARENT_BRUSH));
    dc.DrawRectangle(0, 0, size.x, size.y);
}

AMSMaterialsSetting::~AMSMaterialsSetting()
{
    m_comboBox_filament->Disconnect(wxEVT_COMMAND_COMBOBOX_SELECTED, wxCommandEventHandler(AMSMaterialsSetting::on_select_filament), NULL, this);
    m_comboBox_filament->Unbind(EVT_DROPDOWN_ITEM_ACTION, &AMSMaterialsSetting::on_toggle_favorite_filament, this);
    m_comboBox_cali_result->Disconnect(wxEVT_COMMAND_COMBOBOX_SELECTED, wxCommandEventHandler(AMSMaterialsSetting::on_select_cali_result), NULL, this);
}

void AMSMaterialsSetting::input_min_finish()
{
    if (m_input_nozzle_min->GetTextCtrl()->GetValue().empty()) return;

    auto val = std::atoi(m_input_nozzle_min->GetTextCtrl()->GetValue().c_str());

    if (val < FILAMENT_MIN_TEMP || val > FILAMENT_MAX_TEMP) {
        warning_text->Show();
    } else {
        warning_text->Hide();
    }
    Layout();
    Fit();
}

void AMSMaterialsSetting::input_max_finish()
{
    if (m_input_nozzle_max->GetTextCtrl()->GetValue().empty()) return;

    auto val = std::atoi(m_input_nozzle_max->GetTextCtrl()->GetValue().c_str());

    if (val < FILAMENT_MIN_TEMP || val > FILAMENT_MAX_TEMP) {
        warning_text->Show();
    }
    else {
        warning_text->Hide();
    }
    Layout();
    Fit();
}

void AMSMaterialsSetting::update()
{
    if (obj) {
        update_widgets();
        update_filament_editing(obj->is_in_printing() || obj->can_resume());
    }
}

void AMSMaterialsSetting::update_filament_editing(bool is_printing)
{
    if (is_printing) {
        m_comboBox_filament->Enable(obj->allows_slot_edit_while_printing());
        m_comboBox_cali_result->Enable(obj->allows_slot_edit_while_printing());
        m_button_confirm->Show(obj->allows_slot_edit_while_printing());
        m_button_reset->Show(obj->allows_slot_edit_while_printing());
    }
    else {
        m_comboBox_filament->Enable(true);
        m_comboBox_cali_result->Enable(true);
        m_button_reset->Show(true);
        m_button_confirm->Show(true);
    }

    // A third-party tray owns its temp range; BBL RFID trays keep the read-only preset values.
    // Only the OrcaSonar agent accepts the temp fields, so other agents stay read-only.
    const bool is_orca_agent = obj && obj->printer_agent_id == ORCA_PRINTER_AGENT_ID;
    const bool can_edit = !is_printing || obj->allows_slot_edit_while_printing();
    m_input_nozzle_min->Enable(m_is_third && can_edit && is_orca_agent);
    m_input_nozzle_max->Enable(m_is_third && can_edit && is_orca_agent);

    if (!m_is_third) {
        m_tip_readonly->SetLabelText(wxEmptyString);
        m_tip_readonly->Hide();
    }
    else {
        if (!obj->allows_slot_edit_while_printing()) {
            if (!is_virtual_tray()) {
                m_tip_readonly->SetLabelText(_L("Setting AMS slot information while printing is not supported"));
            } else {
                m_tip_readonly->SetLabelText(_L("Setting Virtual slot information while printing is not supported"));
            }
        } else {
            m_tip_readonly->SetLabelText(wxEmptyString);
        }

        m_tip_readonly->Wrap(FromDIP(380));
        m_tip_readonly->Show(is_printing);
    }

    if (m_view_only) { // Orca: view-only (2D laser/cut) — lock every edit control and hide apply/reset
        m_comboBox_filament->Enable(false);
        m_comboBox_cali_result->Enable(false);
        m_input_nozzle_min->Enable(false);
        m_input_nozzle_max->Enable(false);
        m_input_k_val->Enable(false);
        m_input_n_val->Enable(false);
        m_button_confirm->Hide();
        m_button_reset->Hide();
    }
}

void AMSMaterialsSetting::on_select_reset(wxCommandEvent& event) {
    if (m_view_only) return; // Orca: view-only never commits
    MessageDialog msg_dlg(nullptr, _L("Are you sure you want to clear the filament information?"), wxEmptyString, wxICON_WARNING | wxOK | wxCANCEL);
    auto result = msg_dlg.ShowModal();
    if (result != wxID_OK)
        return;

    m_input_nozzle_min->GetTextCtrl()->SetValue("");
    m_input_nozzle_max->GetTextCtrl()->SetValue("");
    ams_filament_id = "";
    ams_setting_id = "";
    m_filament_selection = -1;
    wxString k_text = "0.000";
    wxString n_text = "0.000";
    m_filament_type = "";
    long nozzle_temp_min_int = 0;
    long nozzle_temp_max_int = 0;
    wxColour color = *wxWHITE;
    char col_buf[10];
    sprintf(col_buf, "%02X%02X%02X00", (int)color.Red(), (int)color.Green(), (int)color.Blue());
    std::string color_str;  // reset use empty string

    std::string   selected_ams_id;
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    if (preset_bundle) {
        const FilamentInfos* selected_info = selected_filament_info();
        for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); it++) {
            if (selected_info && it->filament_id.compare(selected_info->filament_id) == 0) {
                selected_ams_id = it->filament_id;
                break;
            }
        }
    }

    if (obj) {
        if(m_is_third){
            obj->command_ams_filament_settings(ams_id, slot_id, ams_filament_id, ams_setting_id, std::string(col_buf), m_filament_type, nozzle_temp_min_int,
                                               nozzle_temp_max_int);
        }

        // set k / n value
        if (obj->supports_extrusion_cali() && obj->cali_version <= -1 && obj->get_printer_series() == PrinterSeries::SERIES_P1P) {
            // set extrusion cali ratio
            int cali_tray_id = obj->GetFilaSystem()->GetTrayIdByAmsSlotId(ams_id, slot_id); // as Bambu Studio

            double k = 0.0;
            try {
                k_text.ToDouble(&k);
            }
            catch (...) {
                ;
            }

            double n = 0.0;
            try {
                n_text.ToDouble(&n);
            }
            catch (...) {
                ;
            }
            obj->command_extrusion_cali_set(cali_tray_id, "", "", k, n);
        }
        else if (obj->supports_extrusion_cali()) {
            PACalibIndexInfo select_index_info;
            int tray_id = obj->GetFilaSystem()->GetTrayIdByAmsSlotId(ams_id, slot_id); // as Bambu Studio (rack AMS: 28+slot / 37+slot)
            if (is_virtual_tray()) {
                tray_id = ams_id;
                if (obj->is_bbl_agent_printer() && !obj->supports_per_tool_commands()) {
                    tray_id = VIRTUAL_TRAY_DEPUTY_ID;
                }
            }
            select_index_info.tray_id = tray_id;
            select_index_info.ams_id = ams_id;
            select_index_info.slot_id = slot_id;
            select_index_info.nozzle_diameter = obj->GetExtderSystem()->GetNozzleDiameter(0);
            select_index_info.cali_idx = -1;
            select_index_info.filament_id     = selected_ams_id;
            CalibUtils::select_PA_calib_result(select_index_info);
        }
    }
    Close();
}

// Nozzle-context builder for the AMS-edit blacklist check. Factors the blacklist evaluation out of
// on_select_ok and threads rack-gated per-nozzle context (extruder id + nozzle flow + nozzle diameter)
// into CheckFilamentInfo, returning the accumulate-all CheckResult. As a side effect it resolves
// ams_filament_id/ams_setting_id from the matched preset. fila_name is kept as the preset name (not
// the short alias) so the name / name_suffix rules match on the non-rack fleet (no unintended
// activation of e.g. the PLA Glow rule).
static DevFilaBlacklist::CheckResult
sCheckFilamentInfo(PresetBundle*      preset_bundle,
                   MachineObject*     obj,
                   int                ams_id,
                   int                slot_id,
                   const std::string& filament_id,
                   std::string&       ams_filament_id,
                   std::string&       ams_setting_id)
{
    DevFilaBlacklist::CheckResult result;
    if (!preset_bundle || !obj)
        return result;

    // Orca: there is no lookup struct that also carries setting_id, so resolve the (root) preset by
    // scanning the filaments collection for a matching filament_id.
    Preset* fila_preset = nullptr;
    for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); ++it) {
        if (it->filament_id == filament_id) {
            fila_preset = &(*it);
            break;
        }
    }
    if (!fila_preset)
        return result;

    if (wxGetApp().app_config->get("skip_ams_blacklist_check") != "true") {
        std::string filamnt_type;
        fila_preset->get_filament_type(filamnt_type);

        DevFilaBlacklist::CheckFilamentInfo check_info;
        check_info.dev_id              = obj->get_dev_id();
        check_info.model_id            = obj->printer_type;
        check_info.fila_id             = fila_preset->filament_id;
        check_info.fila_type           = filamnt_type;
        check_info.fila_name           = fila_preset->name;
        check_info.has_filament_switch = obj->GetFilaSwitch()->IsInstalled();
        check_info.ams_id              = ams_id;
        check_info.slot_id             = slot_id;

        if (auto vendor = dynamic_cast<ConfigOptionStrings*>(fila_preset->config.option("filament_vendor"));
            vendor && !vendor->values.empty()) {
            check_info.fila_vendor = vendor->values[0];
        }

        check_info.extruder_id = obj->GetFilaSystem()->GetExtruderIdByAmsId(std::to_string(ams_id));

        // Rack-gated per-nozzle context. For a multi-nozzle main extruder on a rack printer (H2C) the
        // specific nozzle is resolved later by the print-dispatch rack mapping, so leave
        // nozzle_flow/nozzle_diameter unset here to keep the high-flow nozzle rules dormant. Every
        // non-rack printer takes the else branch, threading the reported nozzle flow + diameter and
        // thereby activating the high-flow blacklist warnings in the AMS-edit dialog for H2D/H2S/X2D/P2S
        // (and the E3D-kit X1C/P1x).
        DevNozzleSystem* nozzle_system = obj->GetNozzleSystem();
        const bool       rack_supported = nozzle_system && nozzle_system->GetNozzleRack() &&
                                    nozzle_system->GetNozzleRack()->IsSupported();
        if (check_info.extruder_id == MAIN_EXTRUDER_ID && rack_supported) {
            ; // multi-nozzle main extruder on a rack printer — nozzle resolved later by print dispatch
        } else {
            check_info.nozzle_flow = obj->GetFilaSystem()->GetNozzleFlowStringByAmsId(std::to_string(ams_id));
            if (nozzle_system) {
                DevNozzle nozzle = nozzle_system->GetNozzleByPosId(check_info.extruder_id.value_or(-1));
                if (!nozzle.IsEmpty())
                    check_info.nozzle_diameter = nozzle.GetNozzleDiameter();
            }
        }

        result = DevFilaBlacklist::check_filaments_in_blacklist(check_info);
    }

    ams_filament_id = fila_preset->filament_id;
    ams_setting_id  = fila_preset->setting_id;
    return result;
}

void AMSMaterialsSetting::on_select_ok(wxCommandEvent &event)
{
    if (!obj)
        return;

    if (m_view_only) return; // Orca: view-only never commits

    //get filament id
    ams_filament_id = "";
    ams_setting_id = "";

    // the combobox item
    const FilamentInfos* selected_info = selected_filament_info();
    const std::string    filament_id   = selected_info ? selected_info->filament_id : std::string();

    // check filament info (rack-gated per-nozzle blacklist evaluation)
    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    const auto& fila_check_res = sCheckFilamentInfo(preset_bundle, obj, ams_id, slot_id,
                                                    filament_id, ams_filament_id, ams_setting_id);

    if (const auto& prohibit_items = fila_check_res.get_items_by_action("prohibition"); !prohibit_items.empty()) {
        wxString info_msg;
        for (const auto& item : prohibit_items) { info_msg += item.info_msg + "\n"; }
        MessageDialog msg_wingow(nullptr, info_msg, _L("Error"), wxICON_WARNING | wxOK);
        msg_wingow.ShowModal();
        return;
    }

    if (const auto& warning_items = fila_check_res.get_items_by_action("warning"); !warning_items.empty()) {
        std::vector<FilamentWarningInfo> infos;
        for (const auto& item : warning_items) {
            FilamentWarningInfo winfo;
            winfo.info_msg = item.info_msg;
            winfo.wiki_url = item.wiki_url;
            infos.emplace_back(winfo);
        }
        FilamentWarningDialog msg_window(nullptr, _L("Warning"), infos);
        msg_window.ShowModal();
    }

    wxString nozzle_temp_min = m_input_nozzle_min->GetTextCtrl()->GetValue();
    auto     filament = m_comboBox_filament->GetValue();

    wxString nozzle_temp_max = m_input_nozzle_max->GetTextCtrl()->GetValue();

    long nozzle_temp_min_int = 0, nozzle_temp_max_int = 0;
    const bool nozzle_temp_min_parsed = nozzle_temp_min.ToLong(&nozzle_temp_min_int);
    const bool nozzle_temp_max_parsed = nozzle_temp_max.ToLong(&nozzle_temp_max_int);
    wxColour color = m_clr_picker->m_colour;
    std::string tray_color = colour_to_ams_string(color);
    std::vector<std::string> tray_colors;
    int tray_ctype = 2;
    // Only firmware advertising fun2[23] receives the manual multi-color fields.
    if (obj->is_support_filament_manual_multi_color) {
        for (const wxColour& selected_color : m_clr_picker->m_cols) {
            tray_colors.emplace_back(colour_to_ams_string(selected_color));
        }
        if (tray_colors.empty()) {
            tray_colors.emplace_back(tray_color);
        }
        tray_ctype = tray_colors.size() > 1 ? m_clr_picker->ctype : 2;
    }

    const bool nozzle_temp_range_valid =
        nozzle_temp_min_parsed && nozzle_temp_max_parsed &&
        nozzle_temp_min_int >= FILAMENT_MIN_TEMP && nozzle_temp_min_int <= FILAMENT_MAX_TEMP &&
        nozzle_temp_max_int >= FILAMENT_MIN_TEMP && nozzle_temp_max_int <= FILAMENT_MAX_TEMP &&
        nozzle_temp_min_int <= nozzle_temp_max_int;

    if (m_nozzle_temp_unresolved && !nozzle_temp_range_valid) {
        // TRN: The preset could not supply the tray's nozzle temperature range, so the user must enter it.
        MessageDialog msg_dlg(nullptr, _L("Enter a valid nozzle temperature range before saving."), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    if (ams_filament_id.empty() || nozzle_temp_min.empty() || nozzle_temp_max.empty() || m_filament_type.empty()) {
        BOOST_LOG_TRIVIAL(trace) << "Invalid Setting id";
        MessageDialog msg_dlg(nullptr, _L("You need to select the material type and color first."), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    if (nozzle_temp_min_int < FILAMENT_MIN_TEMP || nozzle_temp_min_int > FILAMENT_MAX_TEMP ||
        nozzle_temp_max_int < FILAMENT_MIN_TEMP || nozzle_temp_max_int > FILAMENT_MAX_TEMP) {
        MessageDialog msg_dlg(nullptr,
            wxString::Format(_L("The input value should be greater than %1% and less than %2%"), FILAMENT_MIN_TEMP, FILAMENT_MAX_TEMP),
            wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }
    if (nozzle_temp_min_int > nozzle_temp_max_int) {
        MessageDialog msg_dlg(nullptr, _L("The minimum temperature cannot be greater than the maximum temperature."),
                              wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }


    // Orca: log the tray payload this dialog hands the printer, so the filament_id resolved from the
    // dropdown selection can be checked against the tray_info_idx the AMS actually receives. A
    // BBL-tagged (RFID) tray is read-only here, so nothing is published for it.
    BOOST_LOG_TRIVIAL(info) << "ams_materials_setting: " << (m_is_third ? "sending" : "NOT sending (BBL RFID tray, read-only)")
                            << ", ams_id = " << ams_id << ", slot_id = " << slot_id
                            << ", selected = " << m_comboBox_filament->GetValue().ToStdString()
                            << ", tray_info_idx (filament_id) = " << ams_filament_id
                            << ", setting_id = " << ams_setting_id
                            << ", tray_type = " << m_filament_type
                            << ", tray_color = " << tray_color
                            << ", nozzle_temp_min = " << nozzle_temp_min_int
                            << ", nozzle_temp_max = " << nozzle_temp_max_int;

    // set filament
    if (m_is_third) {
        obj->command_ams_filament_settings(ams_id, slot_id, ams_filament_id, ams_setting_id, tray_color, m_filament_type, nozzle_temp_min_int, nozzle_temp_max_int,
                                           tray_colors, tray_ctype);

        // Refresh the edited tray immediately while its MQTT acknowledgement is pending.
        DevAmsTray* tray = nullptr;
        if (is_virtual_tray()) {
            for (auto& virtual_tray : obj->vt_slot) {
                if (virtual_tray.id == std::to_string(ams_id)) {
                    tray = &virtual_tray;
                    break;
                }
            }
        } else {
            tray = obj->GetFilaSystem()->GetAmsTray(std::to_string(ams_id), std::to_string(slot_id));
        }
        if (tray) {
            tray->color = tray_color;
            tray->cols = tray_colors;
            tray->ctype = tray_ctype;
            tray->set_hold_count();
        }
    }

    //reset param
    wxString k_text = m_input_k_val->GetTextCtrl()->GetValue();
    wxString n_text = m_input_n_val->GetTextCtrl()->GetValue();

    if (obj->supports_extrusion_cali() && obj->cali_version <= -1 && (obj->get_printer_series() != PrinterSeries::SERIES_X1) && !ExtrusionCalibration::check_k_validation(k_text)) {
        wxString k_tips = wxString::Format(_L("Please input a valid value (K in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE);
        wxString kn_tips = wxString::Format(_L("Please input a valid value (K in %.1f~%.1f, N in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE, 0.6, 2.0);
        MessageDialog msg_dlg(nullptr, k_tips, wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    // set k / n value
    if (is_virtual_tray()) {
        double k = 0.0;
        try {
            k_text.ToDouble(&k);
        }
        catch (...) {
            ;
        }
        double n = 0.0;
        try {
            n_text.ToDouble(&n);
        }
        catch (...) {
            ;
        }

        auto vt_tray = ams_id;
        if (obj->is_bbl_agent_printer() && !obj->supports_per_tool_commands()) {
            vt_tray = VIRTUAL_TRAY_DEPUTY_ID;
        }

        if (obj->selects_pa_entry()) {
            PACalibIndexInfo select_index_info;
            select_index_info.tray_id = vt_tray;
            select_index_info.ams_id = ams_id;
            select_index_info.slot_id = 0;
            select_index_info.nozzle_diameter = slot_nozzle_diameter();

            auto cali_select_id = m_comboBox_cali_result->GetSelection();
            if (m_pa_profile_items.size() > 0 && cali_select_id >= 0) {
                select_index_info.cali_idx = m_pa_profile_items[cali_select_id].cali_idx;
                select_index_info.filament_id = m_pa_profile_items[cali_select_id].filament_id;
            }
            else { // default item
                select_index_info.cali_idx = -1;
                select_index_info.filament_id = ams_filament_id;
            }

            CalibUtils::select_PA_calib_result(select_index_info);
        }
        else if (obj->supports_extrusion_cali()) {
            obj->command_extrusion_cali_set(vt_tray, "", "", k, n);
        }
    }
    else {
        int cali_tray_id = obj->GetFilaSystem()->GetTrayIdByAmsSlotId(ams_id, slot_id); // as Bambu Studio
        double k = 0.0;
        try {
            k_text.ToDouble(&k);
        }
        catch (...) {
            ;
        }

        double n = 0.0;
        try {
            n_text.ToDouble(&n);
        }
        catch (...) {
            ;
        }

        if (obj->selects_pa_entry()) {
            PACalibIndexInfo select_index_info;
            select_index_info.tray_id = cali_tray_id;
            select_index_info.ams_id = ams_id;
            select_index_info.slot_id = slot_id;
            select_index_info.nozzle_diameter = slot_nozzle_diameter();

            auto cali_select_id = m_comboBox_cali_result->GetSelection();
            if (m_pa_profile_items.size() > 0 && cali_select_id > 0) {
                select_index_info.cali_idx = m_pa_profile_items[cali_select_id].cali_idx;
                select_index_info.filament_id = m_pa_profile_items[cali_select_id].filament_id;
            }
            else { // default item
                select_index_info.cali_idx    = -1;
                select_index_info.filament_id = ams_filament_id;
            }

            CalibUtils::select_PA_calib_result(select_index_info);
        }
        else if (obj->supports_extrusion_cali()) {
            obj->command_extrusion_cali_set(cali_tray_id, "", "", k, n);
        }
    }
    Close();
}

void AMSMaterialsSetting::on_select_close(wxCommandEvent &event)
{
    Close();
}

void AMSMaterialsSetting::set_color(wxColour color)
{
    //m_clrData->SetColour(color);
    m_clr_picker->is_empty(false);
    m_clr_picker->set_color(color);

    FilamentColor fila_color;
    fila_color.m_colors.insert(color);
    fila_color.EndSet(m_clr_picker->ctype);
    auto clr_query = GUI::wxGetApp().get_filament_color_code_query();
    // ams_filament_id is our OF id; GetFilaColorName looks up filaments_color_codes.json,
    // downloaded from Bambu and keyed by the printer's own ids, so translate for this lookup only.
    auto* agent = GUI::wxGetApp().getAgent();
    m_clr_name->SetLabelText(clr_query->GetFilaColorName(agent ? agent->from_orca_filament_id(ams_filament_id) : ams_filament_id, fila_color));
}

void AMSMaterialsSetting::set_empty_color(wxColour color)
{
    m_clr_picker->is_empty(true);
    m_clr_picker->set_color(color);
    m_clr_picker->set_colors({});
    m_clr_picker->ctype = 2;
    m_clr_name->SetLabelText(wxEmptyString);
}

void AMSMaterialsSetting::set_colors(std::vector<wxColour> colors)
{
    //m_clrData->SetColour(color);
    m_clr_picker->set_colors(colors);

    if (!colors.empty())
    {
        FilamentColor fila_color;
        for (const auto& clr : colors) { fila_color.m_colors.insert(clr); }
        fila_color.EndSet(m_clr_picker->ctype);
        auto clr_query = GUI::wxGetApp().get_filament_color_code_query();
        // ams_filament_id is our OF id; GetFilaColorName looks up filaments_color_codes.json,
        // downloaded from Bambu and keyed by the printer's own ids, so translate for this lookup only.
        auto* agent = GUI::wxGetApp().getAgent();
        m_clr_name->SetLabelText(clr_query->GetFilaColorName(agent ? agent->from_orca_filament_id(ams_filament_id) : ams_filament_id, fila_color));
    }
}

void AMSMaterialsSetting::set_ctype(int ctype)
{
    m_clr_picker->ctype = ctype;
}

void AMSMaterialsSetting::on_picker_color(wxCommandEvent& event)
{
    std::vector<wxColour> colors = m_color_picker_popup.get_selected_colours();
    if (colors.empty()) {
        unsigned int color_num = event.GetInt();
        colors.emplace_back(color_num >> 24 & 0xFF, color_num >> 16 & 0xFF, color_num >> 8 & 0xFF, color_num & 0xFF);
    }
    if (colors.size() > ColorPickerPopup::MAX_EDITABLE_COLORS ||
        (colors.size() > 1 && (!obj || !obj->is_support_filament_manual_multi_color)))
        return;

    set_ctype(m_color_picker_popup.get_selected_ctype());
    set_color(colors.front());
    set_colors(colors);
}

void AMSMaterialsSetting::on_clr_picker(wxMouseEvent &event)
{
    if (m_view_only) return; // Orca: view-only disables color editing
    if(!m_is_third)
        return;

    if (obj->is_in_printing() || obj->can_resume()) {
        if (!obj->allows_slot_edit_while_printing()) {
            return;
        }
    }

    m_color_picker_popup.set_allow_multi_color(obj->is_support_filament_manual_multi_color);
    m_color_picker_popup.set_ams_colours(collect_ams_color_items(obj->GetFilaSystem().get()));
    m_color_picker_popup.set_preset_colours(collect_preset_color_items(ams_filament_id));
    m_color_picker_popup.set_def_colour(m_clr_picker->m_colour, m_clr_picker->m_cols, m_clr_picker->ctype);
    wxPoint img_pos = m_clr_picker->ClientToScreen(wxPoint(0, 0));
    wxPoint popup_pos(img_pos.x - m_color_picker_popup.GetSize().x - FromDIP(95), img_pos.y - FromDIP(65));
    m_color_picker_popup.Position(popup_pos, wxSize(0, 0));
    m_color_picker_popup.Popup();
}

bool AMSMaterialsSetting::is_virtual_tray()
{
    // A generic multi-extruder device owns one external spool per extruder (255 down), not only the
    // Bambu pair; IsVirtualSlot resolves the right set for the active vendor.
    return devPrinterUtil::IsVirtualSlot(ams_id);
}

float AMSMaterialsSetting::slot_nozzle_diameter() const
{
    const int tool = obj->is_opcp() ? obj->get_extruder_id_by_ams_id(std::to_string(ams_id)) : 0;
    return obj->GetExtderSystem()->GetNozzleDiameter(tool);
}

void AMSMaterialsSetting::update_widgets()
{
    if (obj && obj->is_opcp()) {
        // An OPCP printer's slot takes an entry of its pressure-advance table, picked while it keeps one;
        // its K and N are set only through that table (OPCP 05, print.extrusion_cali_sel).
        m_panel_normal->Show();
        m_panel_kn->Show(obj->selects_pa_entry());
    }
    else if (obj && !obj->supports_extrusion_cali()) {
        // No printer-side K/N records: do not offer them.
        m_panel_normal->Show();
        m_panel_kn->Hide();
    }
    else if (obj && obj->get_printer_series() == PrinterSeries::SERIES_X1 && obj->cali_version <= -1) {
        // Low version firmware does not display k value
        m_panel_kn->Hide();
    }
    else if(is_virtual_tray()) // virtual tray
    {
        if (obj)
            m_panel_normal->Show();
        else
            m_panel_normal->Hide();
        m_panel_kn->Show();
    } else if (obj && (obj->ams_support_virtual_tray || obj->cali_version >= 0)) {
        m_panel_normal->Show();
        m_panel_kn->Show();
    } else {
        m_panel_normal->Show();
        m_panel_kn->Hide();
    }
    Layout();
}

bool AMSMaterialsSetting::Show(bool show)
{
    // The colour picker opens over this dialog and goes with it, however the dialog closes.
    if (!show && m_color_picker_popup.IsShown())
        m_color_picker_popup.Dismiss();
    if (show) {
        m_button_confirm->Rescale(); // ORCA re applies size
        m_input_nozzle_max->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
        m_input_nozzle_min->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
        //m_clr_picker->set_color(m_clr_picker->GetParent()->GetBackgroundColour());

        m_ratio_text->Show();
        m_wiki_ctrl->Show();
        m_k_param->Show();
        m_input_k_val->Show();
        Layout();
        Fit();
        wxGetApp().UpdateDlgDarkUI(this);
    }
    return DPIDialog::Show(show);
}

// The nozzle diameter string the filament list is looked up with. The connected extruder's report
// wins; until (or unless) the device reports one, the selected printer profile supplies it, using
// the second nozzle of a multi-nozzle profile - the same value get_printer_names_by_printer_type_
// and_nozzle matches printer preset names against.
static std::string filament_lookup_nozzle_diameter(MachineObject *obj, PresetBundle *preset_bundle)
{
    float machine_diameter = obj != nullptr ? obj->GetExtderSystem()->GetNozzleDiameter(0) : 0.0f;
    if (machine_diameter == 0.0f && preset_bundle != nullptr) {
        const ConfigOption *opt = preset_bundle->printers.get_selected_preset().config.option("nozzle_diameter");
        if (opt != nullptr) {
            const auto &nd = static_cast<const ConfigOptionFloats *>(opt)->values;
            if (!nd.empty())
                machine_diameter = nd.size() > 1 ? nd[1] : nd[0];
        }
    }

    std::ostringstream stream;
    stream << std::fixed << std::setprecision(2) << machine_diameter;
    std::string nozzle_diameter_str = stream.str();
    if (!nozzle_diameter_str.empty() && nozzle_diameter_str.back() == '0')
        nozzle_diameter_str.pop_back();
    return nozzle_diameter_str;
}

// Filament presets the AMS material dropdown offers for the connected machine.
// A machine whose model and nozzle resolve to no installed printer preset - normal for a device the
// user never installed in the Configuration Wizard - falls back to the filament presets the user
// enabled, so the dropdown is not empty. A machine that does resolve keeps its compatibility result,
// even when that is empty: there the empty list is a real answer, not a resolution failure.
static std::vector<Preset *> filament_presets_for_ams_tray(PresetBundle *     preset_bundle,
                                                           const std::string &filament_printer_model,
                                                           const std::string &nozzle_diameter_str,
                                                           bool               include_user_presets)
{
    if (preset_bundle == nullptr)
        return {};

    bool printer_resolved = false;
    if (!filament_printer_model.empty()) {
        std::vector<Preset *> presets = preset_bundle->get_filament_presets_for_machine(
            filament_printer_model, nozzle_diameter_str, include_user_presets, &printer_resolved);
        if (printer_resolved)
            return presets;
    }

    BOOST_LOG_TRIVIAL(info) << "filament_presets_for_ams_tray: no printer preset for model \""
                            << filament_printer_model << "\" at nozzle " << nozzle_diameter_str
                            << "; falling back to the enabled filament presets";
    return preset_bundle->get_enabled_filament_presets(include_user_presets);
}

static void _collect_filament_info(const wxString& shown_name,
                                   const Preset& filament,
                                   std::unordered_map<wxString, wxString>& query_filament_vendors,
                                   std::unordered_map<wxString, wxString>& query_filament_types)
{
    query_filament_vendors[shown_name] = from_u8(filament.config.get_filament_vendor());
    query_filament_types[shown_name] = from_u8(filament.config.get_filament_type());
}

static const char* AMS_FAVORITE_FILAMENT_IDS_KEY = "ams_favorite_filament_ids";

const AMSMaterialsSetting::FilamentInfos* AMSMaterialsSetting::selected_filament_info() const
{
    const int selection = m_comboBox_filament->GetSelection();
    if (selection < 0 || selection >= int(m_filament_list_items.size()) || !m_filament_list_items[selection].is_filament)
        return nullptr;
    return &m_filament_list_items[selection].filament;
}

std::set<std::string> AMSMaterialsSetting::load_favorite_filament_ids() const
{
    std::set<std::string> favorite_ids;
    std::vector<std::string> values;
    const std::string serialized = wxGetApp().app_config->get(AMS_FAVORITE_FILAMENT_IDS_KEY);
    if (!serialized.empty() && Slic3r::unescape_strings_cstyle(serialized, values)) {
        favorite_ids.insert(values.begin(), values.end());
    }
    return favorite_ids;
}

void AMSMaterialsSetting::save_favorite_filament_ids(const std::set<std::string>& favorite_ids)
{
    std::vector<std::string> values(favorite_ids.begin(), favorite_ids.end());
    wxGetApp().app_config->set(AMS_FAVORITE_FILAMENT_IDS_KEY, Slic3r::escape_strings_cstyle(values));
    wxGetApp().app_config->save();
}

void AMSMaterialsSetting::rebuild_filament_dropdown_items(const std::string& selected_filament_id)
{
    std::vector<DropDown::Item> items;
    m_filament_list_items.clear();

    auto append_header = [&items, this](const wxString& label) {
        DropDown::Item item;
        item.text = label;
        item.style = DD_ITEM_STYLE_SPLIT_ITEM | DD_ITEM_STYLE_DISABLED;
        items.push_back(item);
        m_filament_list_items.push_back(FilamentListItem{});
    };

    auto append_filament = [&items, this](const wxString& name) {
        auto info_it = map_filament_items.find(name);
        if (info_it == map_filament_items.end())
            return;

        DropDown::Item item;
        item.text = name;
        items.push_back(item);
        m_filament_list_items.push_back(FilamentListItem{info_it->second, true});
    };

    // Favorites are listed again at the top under their own header. Without any, the list is the
    // plain filament list.
    const std::set<std::string> favorite_ids = load_favorite_filament_ids();
    std::vector<wxString>       favorites;
    for (const wxString& name : m_sorted_filament_items) {
        auto info_it = map_filament_items.find(name);
        if (info_it != map_filament_items.end() && favorite_ids.count(info_it->second.filament_id) > 0)
            favorites.push_back(name);
    }
    if (!favorites.empty()) {
        append_header(_L("Favorite filaments"));
        for (const wxString& name : favorites)
            append_filament(name);
        append_header(_L("All filaments"));
    }
    for (const wxString& name : m_sorted_filament_items)
        append_filament(name);

    int selection_idx = -1;
    if (!selected_filament_id.empty()) {
        for (int i = 0; i < int(m_filament_list_items.size()); ++i) {
            if (m_filament_list_items[i].is_filament && m_filament_list_items[i].filament.filament_id == selected_filament_id) {
                selection_idx = i;
                break;
            }
        }
    }

    // Clear() first: SetItems() keeps the old selection, and SetSelection() ignores an index equal to it,
    // which would leave the previous filament's name on the combo.
    m_comboBox_filament->Clear();
    m_comboBox_filament->SetItems(items);
    update_favorite_stars();
    m_comboBox_filament->SetSelection(selection_idx);
    m_favorites_regroup = false;
}

void AMSMaterialsSetting::update_favorite_stars()
{
    const std::set<std::string> favorite_ids = load_favorite_filament_ids();
    for (size_t i = 0; i < m_filament_list_items.size(); ++i) {
        const FilamentListItem& row = m_filament_list_items[i];
        if (row.is_filament) {
            const bool favorite = favorite_ids.count(row.filament.filament_id) > 0;
            m_comboBox_filament->SetItemActionBitmap(i, favorite ? m_star_filled.bmp() : m_star_empty.bmp());
        }
    }
}

void AMSMaterialsSetting::toggle_favorite_filament(const std::string& filament_id)
{
    if (filament_id.empty())
        return;

    std::set<std::string> favorite_ids = load_favorite_filament_ids();
    auto iter = favorite_ids.find(filament_id);
    if (iter == favorite_ids.end())
        favorite_ids.insert(filament_id);
    else
        favorite_ids.erase(iter);

    save_favorite_filament_ids(favorite_ids);
}

void AMSMaterialsSetting::on_toggle_favorite_filament(wxCommandEvent& evt)
{
    const int index = evt.GetInt();
    if (index < 0 || index >= int(m_filament_list_items.size()) || !m_filament_list_items[index].is_filament)
        return;

    toggle_favorite_filament(m_filament_list_items[index].filament.filament_id);
    update_favorite_stars();
    m_favorites_regroup = true;
}

void AMSMaterialsSetting::Popup(wxString filament, wxString sn, wxString temp_min, wxString temp_max, wxString k, wxString n)
{
    if (!obj) return;
    update_widgets();
    // Orca: this dialog is reused. Never let a temperature from the previous tray survive into
    // this one; the current tray either fills both fields from a resolved preset variant or leaves
    // them empty for explicit user input.
    m_nozzle_temp_unresolved = false;
    m_input_nozzle_min->GetTextCtrl()->SetValue(wxEmptyString);
    m_input_nozzle_max->GetTextCtrl()->SetValue(wxEmptyString);
    warning_text->Hide();
    bool nozzle_temp_applied = false;
    // set default value
    if (k.IsEmpty())
        k = "0.000";
    if (n.IsEmpty())
        n = "0.000";

    m_input_k_val->GetTextCtrl()->SetValue(k);
    m_input_n_val->GetTextCtrl()->SetValue(n);
    // Tray values are re-supplied by every caller; clear so a previous popup cannot leak in.
    m_input_nozzle_min->GetTextCtrl()->SetValue(wxEmptyString);
    m_input_nozzle_max->GetTextCtrl()->SetValue(wxEmptyString);

    wxString bambu_filament_name;
    std::unordered_map<wxString, wxString> query_filament_vendors;// some information for sort
    std::unordered_map<wxString, wxString> query_filament_types;  //

    std::set<std::string> filament_id_set;
    m_sorted_filament_items.clear();
    // The alias keyed map has to start empty: it is a member, so a stale alias left by an earlier
    // popup (a different printer, a different nozzle) would resolve to that printer's filament_id.
    map_filament_items.clear();
    PresetBundle *        preset_bundle = wxGetApp().preset_bundle;
    // The connected device may not have reported its nozzle yet (or at all), so the selected
    // printer profile supplies the lookup diameter until it does. The value is kept for
    // on_select_filament() so both halves resolve the filament list against the same nozzle.
    m_filament_lookup_nozzle_diameter = filament_lookup_nozzle_diameter(obj, preset_bundle);
    const std::string nozzle_diameter_str = m_filament_lookup_nozzle_diameter;
    // The device's model id is optional, and the selected profile may have no printer_model either,
    // so the id alone can resolve to nothing; the helper falls back to the selected profile's model,
    // and filament_presets_for_ams_tray() falls back to the enabled presets when neither yields an
    // installed printer preset.
    const std::string filament_printer_model = resolve_filament_printer_model(obj->printer_type, preset_bundle);

    // Orca: an OPCP printer may report a valid tray_type with an empty tray_info_idx (OPCP 06), so
    // no preset matches the empty id. Match the generic preset by type before the loop below, which
    // then fills the temperature range and selects it.
    if (preset_bundle && obj->is_opcp() && ams_filament_id.empty() && !m_filament_type.empty()) {
        std::string generic_name;
        if (auto generic = PresetBundle::find_generic_preset_for_type(preset_bundle->filaments, m_filament_type, generic_name);
            generic != preset_bundle->filaments.end()) {
            ams_filament_id = generic->filament_id;
            ams_setting_id  = generic->setting_id;
        }
    }

    if (preset_bundle) {
        BOOST_LOG_TRIVIAL(trace) << "system_preset_bundle filament number=" << preset_bundle->filaments.size();
        for (Preset *filament_it : filament_presets_for_ams_tray(
                 preset_bundle, filament_printer_model, nozzle_diameter_str, obj->is_support_user_preset)) {
            if (!filament_id_set.insert(filament_it->filament_id).second)
                continue;
            const wxString alias = from_u8(preset_bundle->filaments.get_preset_alias(*filament_it, true));
            if (alias.empty())
                continue;

            m_sorted_filament_items.push_back(alias);
            _collect_filament_info(alias, *filament_it, query_filament_vendors, query_filament_types);

            FilamentInfos filament_infos;
            filament_infos.filament_id = filament_it->filament_id;
            filament_infos.setting_id  = filament_it->setting_id;
            map_filament_items[alias]  = filament_infos;

            if (filament_it->filament_id == ams_filament_id) {
                bambu_filament_name = alias;


                // update if nozzle_temperature_range is found
                const int variant_index = get_filament_variant_index(*filament_it, nozzle_diameter_str);
                if (variant_index < 0) {
                    BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                               << " unresolved filament variant, leaving nozzle temperature unset";
                } else {
                    bool min_set = false;
                    bool max_set = false;
                    ConfigOption *opt_min = filament_it->config.option("nozzle_temperature_range_low");
                    if (opt_min) {
                        ConfigOptionInts *opt_min_ints = dynamic_cast<ConfigOptionInts *>(opt_min);
                        if (opt_min_ints) {
                            wxString text_nozzle_temp_min = wxString::Format("%d", opt_min_ints->get_at(variant_index));
                            m_input_nozzle_min->GetTextCtrl()->SetValue(text_nozzle_temp_min);
                            min_set = true;
                        }
                    }
                    ConfigOption *opt_max = filament_it->config.option("nozzle_temperature_range_high");
                    if (opt_max) {
                        ConfigOptionInts *opt_max_ints = dynamic_cast<ConfigOptionInts *>(opt_max);
                        if (opt_max_ints) {
                            wxString text_nozzle_temp_max = wxString::Format("%d", opt_max_ints->get_at(variant_index));
                            m_input_nozzle_max->GetTextCtrl()->SetValue(text_nozzle_temp_max);
                            max_set = true;
                        }
                    }
                    nozzle_temp_applied = min_set && max_set;
                }
            }
        }
    }

    if (!sn.empty()) {
        m_sn_number->SetLabel(sn);
        m_panel_SN->Show();
    }
    else {
        m_panel_SN->Hide();
    }

    if (obj) {
        if (!m_is_third) {
            m_comboBox_filament->Hide();
            m_readonly_filament->Show();
            if (bambu_filament_name.empty()) {
                m_readonly_filament->SetLabel("Bambu " + filament);
            }
            else {
                m_readonly_filament->SetLabel(bambu_filament_name);
            }

            m_input_nozzle_min->GetTextCtrl()->SetValue(temp_min);
            m_input_nozzle_max->GetTextCtrl()->SetValue(temp_max);
        }
        else {
            m_comboBox_filament->Show();
            m_readonly_filament->Hide();
            // A printer-set tray carries its own temps; the preset selection only fills
            // them when the tray has none.
            if (!temp_min.IsEmpty() && temp_min != "0")
                m_input_nozzle_min->GetTextCtrl()->SetValue(temp_min);
            if (!temp_max.IsEmpty() && temp_max != "0")
                m_input_nozzle_max->GetTextCtrl()->SetValue(temp_max);
        }

        // Orca: a third-party tray has no trusted tray temperature payload, so it must come from
        // the preset variant. If that is unresolved, keep the fields empty and let the user enter a
        // valid range explicitly; the singleton dialog must never show the previous tray's values.
        if (m_is_third) {
            m_nozzle_temp_unresolved = !nozzle_temp_applied;
            if (m_nozzle_temp_unresolved) {
                m_input_nozzle_min->GetTextCtrl()->SetValue(wxEmptyString);
                m_input_nozzle_max->GetTextCtrl()->SetValue(wxEmptyString);
            }
        }
        else {
            m_nozzle_temp_unresolved = false;
        }
        m_input_nozzle_min->Enable(m_is_third && m_nozzle_temp_unresolved && !m_view_only);
        m_input_nozzle_max->Enable(m_is_third && m_nozzle_temp_unresolved && !m_view_only);

        if (obj->cali_version >= 0) {
            m_title_pa_profile->Show();
            m_comboBox_cali_result->Show();
            m_input_k_val->Disable();
        }
        else {
            m_title_pa_profile->Hide();
            m_comboBox_cali_result->Hide();
            m_input_k_val->Enable();
        }

        m_button_reset->Show();
        //m_button_confirm->Show();
    }

    // Sort the filaments
    {
        std::unordered_map<wxString, int> selected_filament_ranks;

        // Helper lambda to find a filament Preset by name. We can call this multiple times to walk the inheritance chain and find the base filament.
        auto find_filament_by_name = [](const std::string& wanted, const PresetCollection& filaments) -> const Preset* {
            for (auto it = filaments.begin(); it != filaments.end(); ++it) {
                if (it->name == wanted) {
                    return &(*it);
                }
            }
            return nullptr;
        };

        // For each active filament preset, find its base filament alias and promote it in extruder order.
        auto        bundle       = wxGetApp().preset_bundle;
        const auto& preset_names = bundle->filament_presets;
        for (size_t i = preset_names.size(); i-- > 0; ) {
            std::string wanted = preset_names[i];
            const int sort_rank = -static_cast<int>(preset_names.size() - i);
            
            const Preset* match = nullptr;

            do {
                auto find_result = find_filament_by_name(wanted, bundle->filaments);
                if (!find_result) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << " No available filament name matches " << wanted;
                    break;
                }

                match = find_result;

                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Found available filament matching current preset name " << wanted
                                        << " - Name: " << match->name << " - Alias: " << match->alias
                                        << " - Inherits: " << match->inherits();

                if (match->inherits().length() == 0) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " No more inherits so we reached the base filament";
                    break;
                }

                wanted = match->inherits();
            } while (1); // Or loop while (match->alias.length() == 0) because existence of alias and inherits on a Preset seem to be exclusive

            if (!match) {
                continue;
            }

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Update filament rank to " + std::to_string(sort_rank) + " for preset Name: "
                                    << match->name << " - Alias: " << match->alias;
            selected_filament_ranks.insert_or_assign(from_u8(match->alias), sort_rank);
        }
        
        static const std::vector<wxString> sorted_vendors { "Generic" };
        static const std::vector<wxString> sorted_types { "PLA", "PETG", "ABS", "TPU" };
        auto priority_rank = [](const std::vector<wxString>& priorities, const wxString& value) {
            const auto iter = std::find_if(priorities.begin(), priorities.end(), [&value](const wxString& priority) {
                return priority.CmpNoCase(value) == 0;
            });
            return iter - priorities.begin();
        };
        auto _filament_sorter = [&query_filament_vendors, &query_filament_types, &selected_filament_ranks, &priority_rank](const wxString& left, const wxString& right) -> bool
        {
            { // Compare selected filament order
                const auto& iter1 = selected_filament_ranks.find(left);
                int selected_order1 = (iter1 != selected_filament_ranks.end()) ? iter1->second : INT_MAX;

                const auto& iter2 = selected_filament_ranks.find(right);
                int selected_order2 = (iter2 != selected_filament_ranks.end()) ? iter2->second : INT_MAX;
                if (selected_order1 != selected_order2)
                {
                    return selected_order1 < selected_order2;
                }
            }
            { // Compare vendor
                const wxString& vendor1 = query_filament_vendors.at(left);
                const wxString& vendor2 = query_filament_vendors.at(right);
                const auto      rank1   = priority_rank(sorted_vendors, vendor1);
                const auto      rank2   = priority_rank(sorted_vendors, vendor2);
                if (rank1 != rank2)
                    return rank1 < rank2;

                const int vendor_compare = vendor1.CmpNoCase(vendor2);
                if (vendor_compare != 0)
                    return vendor_compare < 0;
            }
            { // Compare type
                const wxString& type1 = query_filament_types.at(left);
                const wxString& type2 = query_filament_types.at(right);
                const auto      rank1 = priority_rank(sorted_types, type1);
                const auto      rank2 = priority_rank(sorted_types, type2);
                if (rank1 != rank2)
                    return rank1 < rank2;

                const int type_compare = type1.CmpNoCase(type2);
                if (type_compare != 0)
                    return type_compare < 0;
            }

            const int name_compare = left.CmpNoCase(right);
            return name_compare != 0 ? name_compare < 0 : left < right;
        };

        std::sort(m_sorted_filament_items.begin(), m_sorted_filament_items.end(), _filament_sorter);
    }

    if (m_sorted_filament_items.empty())
        BOOST_LOG_TRIVIAL(warning) << "ams_materials_setting: no filament presets for printer model \""
                                   << filament_printer_model << "\" at nozzle " << nozzle_diameter_str;

    rebuild_filament_dropdown_items(ams_filament_id);
    int selection_idx = m_comboBox_filament->GetSelection();
    m_comboBox_from_printer = true;
    post_select_event(selection_idx);

    if (selection_idx < 0) {
        m_comboBox_filament->SetValue(wxEmptyString);
    }

    update();
    Layout();
    Fit();
    ShowModal();
}

void AMSMaterialsSetting::post_select_event(int index) {
    wxCommandEvent event(wxEVT_COMBOBOX);
    event.SetInt(index);
    event.SetEventObject(m_comboBox_filament);
    wxPostEvent(m_comboBox_filament, event);
}

void AMSMaterialsSetting::on_select_cali_result(wxCommandEvent &evt)
{
    m_pa_cali_select_id = evt.GetSelection();
    if (m_pa_cali_select_id >= 0) {
        m_input_k_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[m_pa_cali_select_id].k_value));
        m_input_n_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[m_pa_cali_select_id].n_coef));
    }
    else{
        m_input_k_val->GetTextCtrl()->SetValue(std::to_string(0.00));
        m_input_n_val->GetTextCtrl()->SetValue(std::to_string(0.00));
    }
}

int AMSMaterialsSetting::get_filament_variant_index(const Preset &filament, const std::string &nozzle_diameter_str)
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;
    if (!obj || !preset_bundle)
        return -1;
    // The model resolves as for the filament list, so a device whose model id names no installed printer
    // (an OPCP printer's is optional) takes the selected profile's model, as its dropdown did.
    const Preset *printer = resolve_filament_printer_preset(obj->printer_type, nozzle_diameter_str, preset_bundle);
    if (!printer)
        return -1;
    const int extruder_id = obj->get_extruder_id_by_ams_id(std::to_string(ams_id));
    if (extruder_id < 0 || !obj->GetExtderSystem() || extruder_id >= obj->GetExtderSystem()->GetTotalExtderCount())
        return -1;
    const int preset_extruder_index = obj->get_preset_extruder_index(extruder_id);
    if (preset_extruder_index < 0) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                   << " unmapped device extruder, ams_id: " << ams_id << " extruder_id: " << extruder_id;
        return -1;
    }
    return PresetBundle::get_filament_variant_index(filament.config, printer->config, preset_extruder_index,
                                                    DevNozzle::ToNozzleVolumeType(obj->GetExtderSystem()->GetNozzleFlowType(extruder_id)));
}

void AMSMaterialsSetting::on_select_filament(wxCommandEvent &evt)
{
    // True for the popup's own initial selection: the dialog pre-filled the tray's
    // temps, so the matching preset must not overwrite them.
    const bool initial_printer_selection = m_comboBox_from_printer;

    m_filament_type = "";
    bool nozzle_temp_applied = false;
    const FilamentInfos* selected_info = selected_filament_info();
    PresetBundle* preset_bundle = wxGetApp().preset_bundle;
    std::string filament_printer_model;
    if (preset_bundle) {
        if (obj) {
            filament_printer_model = resolve_filament_printer_model(obj->printer_type, preset_bundle);
        }
        // Reuse the diameter Popup() built the dropdown with. A fresh device reading could have
        // changed (firmware may report the nozzle after the popup opens) and would resolve a
        // different preset list than the one the user is picking from. An empty value means the
        // event came from outside a Popup, so read the current one.
        const std::string nozzle_diameter_str = m_filament_lookup_nozzle_diameter.empty()
                                                    ? filament_lookup_nozzle_diameter(obj, preset_bundle)
                                                    : m_filament_lookup_nozzle_diameter;
        // Resolve the selection against the same list Popup() built the dropdown from, so the two
        // halves of the dialog cannot disagree about which filaments this machine can use.
        if (selected_info && obj) {
            const std::string& filament_id = selected_info->filament_id;
            for (Preset *it : filament_presets_for_ams_tray(
                     preset_bundle, filament_printer_model, nozzle_diameter_str, obj->is_support_user_preset)) {
                if (it->filament_id != filament_id)
                    continue;
                if (!initial_printer_selection) {
                    // ) if nozzle_temperature_range is found
                    const int variant_index = get_filament_variant_index(*it, nozzle_diameter_str);
                    if (variant_index < 0) {
                        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << " " << __LINE__
                                                   << " unresolved filament variant, leaving nozzle temperature unset";
                    } else {
                        bool min_set = false;
                        bool max_set = false;
                        ConfigOption* opt_min = it->config.option("nozzle_temperature_range_low");
                        if (opt_min) {
                            ConfigOptionInts* opt_min_ints = dynamic_cast<ConfigOptionInts*>(opt_min);
                            if (opt_min_ints) {
                                wxString text_nozzle_temp_min = wxString::Format("%d", opt_min_ints->get_at(variant_index));
                                m_input_nozzle_min->GetTextCtrl()->SetValue(text_nozzle_temp_min);
                                min_set = true;
                            }
                        }
                        ConfigOption* opt_max = it->config.option("nozzle_temperature_range_high");
                        if (opt_max) {
                            ConfigOptionInts* opt_max_ints = dynamic_cast<ConfigOptionInts*>(opt_max);
                            if (opt_max_ints) {
                                wxString text_nozzle_temp_max = wxString::Format("%d", opt_max_ints->get_at(variant_index));
                                m_input_nozzle_max->GetTextCtrl()->SetValue(text_nozzle_temp_max);
                                max_set = true;
                            }
                        }
                        nozzle_temp_applied = min_set && max_set;
                    }
                }
                ConfigOption* opt_type = it->config.option("filament_type");
                bool found_filament_type = false;
                if (opt_type) {
                    ConfigOptionStrings* opt_type_strs = dynamic_cast<ConfigOptionStrings*>(opt_type);
                    if (opt_type_strs) {
                        found_filament_type = true;
                        //m_filament_type = opt_type_strs->get_at(0);
                        std::string display_filament_type;
                        m_filament_type = it->config.get_filament_type(display_filament_type);
                    }
                }
                if (!found_filament_type)
                    m_filament_type = "";

                break;
            }
        }
    }
    if (m_is_third) {
        // Orca: never publish the old "0" fallback for an editable third-party tray. If the preset
        // variant did not supply both bounds, clear them and require explicit valid user input.
        // The popup's own initial selection is exempt: Popup() already resolved the tray's temps
        // into the fields and set m_nozzle_temp_unresolved for them, and that event must not
        // overwrite either.
        if (!initial_printer_selection) {
            m_nozzle_temp_unresolved = !nozzle_temp_applied;
            if (m_nozzle_temp_unresolved) {
                m_input_nozzle_min->GetTextCtrl()->SetValue(wxEmptyString);
                m_input_nozzle_max->GetTextCtrl()->SetValue(wxEmptyString);
            }
            m_input_nozzle_min->Enable(m_nozzle_temp_unresolved && !m_view_only);
            m_input_nozzle_max->Enable(m_nozzle_temp_unresolved && !m_view_only);
        }
    } else {
        // Read-only BBL display: keep the previous empty fallback, but this path never publishes.
        m_nozzle_temp_unresolved = false;
        if (m_input_nozzle_min->GetTextCtrl()->GetValue().IsEmpty()) {
            m_input_nozzle_min->GetTextCtrl()->SetValue("0");
        }
        if (m_input_nozzle_max->GetTextCtrl()->GetValue().IsEmpty()) {
            m_input_nozzle_max->GetTextCtrl()->SetValue("0");
        }
        m_input_nozzle_min->Enable(false);
        m_input_nozzle_max->Enable(false);
    }
    warning_text->Hide();

    m_filament_selection = evt.GetSelection();

    //reset cali
    int cali_select_idx = -1;

    if ( !this->obj || m_filament_selection < 0 || !selected_info) {
        m_input_k_val->Enable(false);
        m_input_n_val->Enable(false);
        m_button_confirm->Disable(); // ORCA No need to change style
        m_comboBox_cali_result->Clear();
        m_comboBox_cali_result->SetValue(wxEmptyString);
        if (!initial_printer_selection) {
            m_input_k_val->GetTextCtrl()->SetValue(wxEmptyString);
            m_input_n_val->GetTextCtrl()->SetValue(wxEmptyString);
        }
        m_comboBox_from_printer = false;
        return;
    }
    else {
        if (!m_view_only)
            m_button_confirm->Enable(true);  // ORCA No need to change style
    }

    //filament id
    ams_filament_id = "";
    ams_setting_id = "";

    if (selected_info) {
        ams_filament_id = selected_info->filament_id;
        ams_setting_id  = selected_info->setting_id;
    }

    if (!ams_filament_id.empty())
        m_clr_picker->is_empty(false);

    wxArrayString items;
    m_pa_profile_items.clear();
    m_comboBox_cali_result->SetValue(wxEmptyString);

    auto get_cali_index = [this](const std::string& str) -> int{
        for (int i = 0; i < int(m_pa_profile_items.size()); ++i) {
            if (m_pa_profile_items[i].name == str)
                return i;
        }
        return 0;
    };

    int extruder_id = obj->get_extruder_id_by_ams_id(std::to_string(ams_id));
    if (obj->is_nozzle_flow_type_supported() && (obj->GetExtderSystem()->GetNozzleFlowType(extruder_id) == NozzleFlowType::NONE_FLOWTYPE))
    {
        MessageDialog dlg(nullptr, _L("The nozzle flow is not set. Please set the nozzle flow rate before editing the filament.\n'Device -> Print parts'"), _L("Warning"), wxICON_WARNING | wxOK);
        dlg.ShowModal();
    }

    NozzleFlowType nozzle_flow_type = obj->GetExtderSystem()->GetNozzleFlowType(extruder_id);
    NozzleVolumeType nozzle_volume_type = NozzleVolumeType::nvtStandard;
    if (nozzle_flow_type != NozzleFlowType::NONE_FLOWTYPE)
    {
        nozzle_volume_type = NozzleVolumeType(nozzle_flow_type - 1);
    }

    if (obj->cali_version >= 0) {
        // add default item
        PACalibResult default_item;
        default_item.cali_idx = -1;
        default_item.filament_id = ams_filament_id;
        if (obj->GetConfig()->SupportCalibrationPA_FlowAuto()) {
            default_item.k_value = -1;
            default_item.n_coef  = -1;
        }
        else {
            get_default_k_n_value(ams_filament_id, default_item.k_value, default_item.n_coef);
        }
        m_pa_profile_items.emplace_back(default_item);
        items.push_back(_L("Default"));

        m_input_k_val->GetTextCtrl()->SetValue(wxEmptyString);
        std::vector<PACalibResult> cali_history = this->obj->pa_calib_tab;
        for (auto cali_item : cali_history) {
            if (cali_item.filament_id == ams_filament_id) {
                // Every table holds entries by tool, diameter and flow; legacy entries without a
                // nozzle label still carry their volume type.
                if (!obj->pa_entry_fits_tool(cali_item, extruder_id) ||
                    (!obj->is_opcp() && cali_item.nozzle_volume_type != nozzle_volume_type)) {
                    continue;
                }
                items.push_back(from_u8(cali_item.name));
                m_pa_profile_items.push_back(cali_item);
            }
        }

        m_comboBox_cali_result->Set(items);
        if (is_virtual_tray()) {
            if (initial_printer_selection) {
                for (auto slot : obj->vt_slot) {
                    if (slot.id == std::to_string(ams_id))
                        cali_select_idx = CalibUtils::get_selected_calib_idx(m_pa_profile_items, slot.cali_idx);
                }

                if (cali_select_idx >= 0)
                    m_comboBox_cali_result->SetSelection(cali_select_idx);
                else
                    m_comboBox_cali_result->SetSelection(0);
            }
            else {
                int index = get_cali_index(m_comboBox_filament->GetLabel().ToStdString());
                m_comboBox_cali_result->SetSelection(index);
            }
        }
        else {
            if (initial_printer_selection) {
                DevAmsTray* selected_tray = this->obj->GetFilaSystem()->GetAmsTray(std::to_string(ams_id), std::to_string(slot_id));
                if (!selected_tray)
                {
                    m_comboBox_from_printer = false;
                    return;
                }

                cali_select_idx = CalibUtils::get_selected_calib_idx(m_pa_profile_items, selected_tray->cali_idx);
                if (cali_select_idx < 0)
                {
                    BOOST_LOG_TRIVIAL(info) << "extrusion_cali_status_error: cannot find pa profile, ams_id = " << ams_id
                        << ", slot_id = " << slot_id << ", cali_idx = " << selected_tray->cali_idx;
                    cali_select_idx = 0;
                }
                m_comboBox_cali_result->SetSelection(cali_select_idx);
            }
            else {
                int index = get_cali_index(m_comboBox_filament->GetLabel().ToStdString());
                m_comboBox_cali_result->SetSelection(index);
            }
        }

        if (cali_select_idx >= 0) {
            m_input_k_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[cali_select_idx].k_value));
            m_input_n_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[cali_select_idx].n_coef));
        }
        else {
            m_input_k_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[0].k_value));
            m_input_n_val->GetTextCtrl()->SetValue(float_to_string_with_precision(m_pa_profile_items[0].n_coef));
        }
    }
    else {
        if (!ams_filament_id.empty()) {
            //m_input_k_val->GetTextCtrl()->SetValue("0.00");
            m_input_k_val->Enable(!m_view_only);
        }
        else {
            //m_input_k_val->GetTextCtrl()->SetValue("0.00");
            m_input_k_val->Disable();
        }
    }

    m_comboBox_from_printer = false;
}

void AMSMaterialsSetting::on_dpi_changed(const wxRect &suggested_rect)
{
    m_input_nozzle_max->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
    m_input_nozzle_min->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
    m_input_k_val->GetTextCtrl()->SetSize(wxSize(-1, FromDIP(20)));
    m_clr_picker->msw_rescale();
    //degree->msw_rescale();
    //bitmap_max_degree->SetBitmap(degree->bmp());
    //bitmap_min_degree->SetBitmap(degree->bmp());
    m_button_reset->Rescale(); // ORCA
    m_button_confirm->Rescale(); // ORCA
    m_button_close->Rescale(); // ORCA
    // An open list would keep the measurements of the old stars, so close it before replacing them.
    m_comboBox_filament->CloseDropdown();
    m_star_filled.msw_rescale();
    m_star_empty.msw_rescale();
    update_favorite_stars();
    this->Refresh();
}

ColorPicker::ColorPicker(wxWindow* parent, wxWindowID id, const wxPoint& pos /*= wxDefaultPosition*/, const wxSize& size /*= wxDefaultSize*/)
{
    wxWindow::Create(parent, id, pos, size);

    SetSize(wxSize(FromDIP(25), FromDIP(25)));
    SetMinSize(wxSize(FromDIP(25), FromDIP(25)));
    SetMaxSize(wxSize(FromDIP(25), FromDIP(25)));

    Bind(wxEVT_PAINT, &ColorPicker::paintEvent, this);

    m_bitmap_border = create_scaled_bitmap("color_picker_border", nullptr, 25);
    m_bitmap_border_dark = create_scaled_bitmap("color_picker_border_dark", nullptr, 25);
    m_bitmap_transparent_def = ScalableBitmap(this, "transparent_color_picker", 25);
    m_bitmap_transparent = create_scaled_bitmap("transparent_color_picker", nullptr, 25);
}

ColorPicker::~ColorPicker(){}

void ColorPicker::msw_rescale()
{
    m_bitmap_border = create_scaled_bitmap("color_picker_border", nullptr, 25);
    m_bitmap_border_dark = create_scaled_bitmap("color_picker_border_dark", nullptr, 25);
    m_bitmap_transparent_def.msw_rescale();

    Refresh();
}

void ColorPicker::set_color(wxColour col)
{
    if (m_colour != col && col.Alpha() != 0 && col.Alpha() != 255 && col.Alpha() != 254) {
        transparent_changed = true;
    }
    m_colour = col;
    Refresh();
}

void ColorPicker::set_colors(std::vector<wxColour> cols)
{
    m_cols = cols;
    Refresh();
}

void ColorPicker::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    render(dc);
}

void ColorPicker::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y, 24);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    if (m_show_full && m_cols.size() > 1) {
        wxGCDC graphics(wxGraphicsContext::CreateFromUnknownDC(dc));
        doRender(graphics);
        return;
    }
    doRender(dc);
#endif
}

void ColorPicker::doRender(wxDC& dc)
{
    wxSize     size = GetSize();
    auto alpha = m_colour.Alpha();
    auto radius = m_show_full ? size.x / 2 - FromDIP(1) : size.x / 2;
    if (m_selected) radius -= FromDIP(1);

    if (m_show_full && m_cols.size() > 1) {
        if (ctype == 0) {
            const wxRect rect(size.x / 2 - radius, size.y / 2 - radius, 2 * radius, 2 * radius);
            draw_rounded_filament_swatch(dc, rect, m_cols, true, radius);
        }
        else {
            float ev_angle = 360.0 / m_cols.size();
            const float overlap = 2.0f;
            wxPoint center(size.x / 2, size.y / 2);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(m_cols.front()));
            dc.DrawCircle(center.x, center.y, radius);
            for (int i = 0; i < m_cols.size(); i++) {
                dc.SetBrush(m_cols[i]);
                float startAngle = 270.0f + i * ev_angle;
                float endAngle = startAngle + ev_angle;
                dc.DrawEllipticArc(center.x - radius, center.y - radius, 2 * radius, 2 * radius, startAngle - overlap, endAngle + overlap);
            }
        }
    }
    else if (alpha == 0) {
        wxSize bmp_size = m_bitmap_transparent_def.GetBmpSize();
        int center_x = (size.x - bmp_size.x) / 2;
        int center_y = (size.y - bmp_size.y) / 2;
        dc.DrawBitmap(m_bitmap_transparent_def.bmp(), center_x, center_y);
    }
    else if (alpha != 254 && alpha != 255) {
        if (transparent_changed) {
            std::string rgb = (m_colour.GetAsString(wxC2S_HTML_SYNTAX)).ToStdString();
            if (rgb.size() == 9) {
                //delete alpha value
                rgb = rgb.substr(0, rgb.size() - 2);
            }
            float alpha_f = 0.7 * m_colour.Alpha() / 255.0;
            std::vector<std::string> replace;
            replace.push_back(rgb);
            std::string fill_replace = "fill-opacity=\"" + std::to_string(alpha_f);
            replace.push_back(fill_replace);
            m_bitmap_transparent = ScalableBitmap(this, "transparent_color_picker", 25, false, false, true, replace).bmp();
            transparent_changed = false;
        }
            wxSize bmp_size = m_bitmap_transparent.GetSize();
            int center_x = (size.x - bmp_size.x) / 2;
            int center_y = (size.y - bmp_size.y) / 2;
            dc.DrawBitmap(m_bitmap_transparent, center_x, center_y);
    }
    else {
        dc.SetPen(wxPen(m_colour));
        dc.SetBrush(wxBrush(m_colour));
        dc.DrawCircle(size.x / 2, size.y / 2, radius);
    }

    if (m_selected) {
        dc.SetPen(wxPen(m_colour));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawCircle(size.x / 2, size.y / 2, size.x / 2);
    }

    if (m_show_full) {
        dc.SetPen(wxPen(wxColour("#6B6B6B")));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawCircle(size.x / 2, size.y / 2, radius);
    }

    if (m_is_empty) {
        dc.SetTextForeground(*wxBLACK);
        auto tsize = dc.GetTextExtent("?");
        auto pot = wxPoint((size.x - tsize.x) / 2, (size.y - tsize.y) / 2);
        dc.DrawText("?", pot);
    }
}

ColorPickerPopup::ColorPickerPopup(wxWindow* parent)
    :PopupWindow(parent, wxBORDER_NONE)
{
    m_def_colors.clear();
    m_def_colors.push_back(wxColour("#FFFFFF"));
    m_def_colors.push_back(wxColour("#fff144"));
    m_def_colors.push_back(wxColour("#DCF478"));
    m_def_colors.push_back(wxColour("#0ACC38"));
    m_def_colors.push_back(wxColour("#057748"));
    m_def_colors.push_back(wxColour("#0d6284"));
    m_def_colors.push_back(wxColour("#0EE2A0"));
    m_def_colors.push_back(wxColour("#76D9F4"));
    m_def_colors.push_back(wxColour("#46a8f9"));
    m_def_colors.push_back(wxColour("#2850E0"));
    m_def_colors.push_back(wxColour("#443089"));
    m_def_colors.push_back(wxColour("#A03CF7"));
    m_def_colors.push_back(wxColour("#F330F9"));
    m_def_colors.push_back(wxColour("#D4B1DD"));
    m_def_colors.push_back(wxColour("#f95d73"));
    m_def_colors.push_back(wxColour("#f72323"));
    m_def_colors.push_back(wxColour("#7c4b00"));
    m_def_colors.push_back(wxColour("#f98c36"));
    m_def_colors.push_back(wxColour("#fcecd6"));
    m_def_colors.push_back(wxColour("#D3C5A3"));
    m_def_colors.push_back(wxColour("#AF7933"));
    m_def_colors.push_back(wxColour("#898989"));
    m_def_colors.push_back(wxColour("#BCBCBC"));
    m_def_colors.push_back(wxColour("#161616"));


    SetBackgroundColour(wxColour(*wxWHITE));

    wxBoxSizer* m_sizer_main = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer* m_sizer_box = new wxBoxSizer(wxVERTICAL);

    m_def_color_box = new StaticBox(this);
    wxBoxSizer* m_sizer_ams = new wxBoxSizer(wxHORIZONTAL);
    auto m_title_ams = new wxStaticText(m_def_color_box, wxID_ANY, _L("AMS"), wxDefaultPosition, wxDefaultSize, 0);
    m_title_ams->SetFont(::Label::Body_14);
    m_title_ams->SetBackgroundColour(wxColour(238, 238, 238));
    m_sizer_ams->Add(m_title_ams, 0, wxALL, 5);
    auto ams_line = new wxPanel(m_def_color_box, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    ams_line->SetBackgroundColour(wxColour("#CECECE"));
    ams_line->SetMinSize(wxSize(-1, 1));
    ams_line->SetMaxSize(wxSize(-1, 1));
    m_sizer_ams->Add(ams_line, 1, wxALIGN_CENTER, 0);


    m_def_color_box->SetCornerRadius(FromDIP(10));
    m_def_color_box->SetBackgroundColor(StateColor(std::pair<wxColour, int>(wxColour(238, 238, 238), StateColor::Normal)));
    m_def_color_box->SetBorderColor(StateColor(std::pair<wxColour, int>(wxColour(238, 238, 238), StateColor::Normal)));

    //ams
    m_ams_fg_sizer = new wxFlexGridSizer(0, 8, 0, 0);
    m_ams_fg_sizer->SetFlexibleDirection(wxBOTH);
    m_ams_fg_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    //other
    m_other_fg_sizer = new wxFlexGridSizer(0, 8, 0, 0);
    m_other_fg_sizer->SetFlexibleDirection(wxBOTH);
    m_other_fg_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);


    for (wxColour col : m_def_colors) {
        auto cp = new ColorPicker(m_def_color_box, wxID_ANY, wxDefaultPosition, wxDefaultSize);
        cp->set_color(col);
        cp->set_colors({col});
        cp->ctype = 2;
        cp->set_selected(false);
        cp->SetBackgroundColour(StateColor::darkModeColorFor(wxColour(238,238,238)));
        set_swatch_automation_name(cp, cp->m_cols);
        m_color_pickers.push_back(cp);
        m_default_color_pickers.push_back(cp);
        m_other_fg_sizer->Add(cp, 0, wxALL, FromDIP(3));
        cp->Bind(wxEVT_LEFT_DOWN, [this, cp](auto& e) {
            set_def_colour(cp->m_colour);

            wxCommandEvent evt(EVT_SELECTED_COLOR);
            unsigned long g_col = ((cp->m_colour.Red() & 0xff) << 24) + ((cp->m_colour.Green() & 0xff) << 16) + ((cp->m_colour.Blue() & 0xff) << 8) + (cp->m_colour.Alpha() & 0xff);
            evt.SetInt(g_col);
            wxPostEvent(GetParent(), evt);
        });
    }

    wxBoxSizer* m_sizer_other = new wxBoxSizer(wxHORIZONTAL);
    auto m_title_other = new wxStaticText(m_def_color_box, wxID_ANY, _L("Other Color"), wxDefaultPosition, wxDefaultSize, 0);
    m_title_other->SetFont(::Label::Body_14);
    m_title_other->SetBackgroundColour(wxColour(238, 238, 238));
    m_sizer_other->Add(m_title_other, 0, wxALL, 5);
    auto other_line = new wxPanel(m_def_color_box, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    other_line->SetMinSize(wxSize(-1, 1));
    other_line->SetMaxSize(wxSize(-1, 1));
    other_line->SetBackgroundColour(wxColour("#CECECE"));
    m_sizer_other->Add(other_line, 1, wxALIGN_CENTER, 0);

    //custom color
    wxBoxSizer* m_sizer_custom = new wxBoxSizer(wxHORIZONTAL);
    auto m_title_custom = new wxStaticText(m_def_color_box, wxID_ANY, _L("Custom Color"), wxDefaultPosition, wxDefaultSize, 0);
    m_title_custom->SetFont(::Label::Body_14);
    m_title_custom->SetBackgroundColour(wxColour(238, 238, 238));
    auto custom_line = new wxPanel(m_def_color_box, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    custom_line->SetBackgroundColour(wxColour("#CECECE"));
    custom_line->SetMinSize(wxSize(-1, 1));
    custom_line->SetMaxSize(wxSize(-1, 1));
    m_sizer_custom->Add(m_title_custom, 0, wxALL, 5);
    m_sizer_custom->Add(custom_line, 1, wxALIGN_CENTER, 0);

    m_custom_cp = new CustomColorSwatch(m_def_color_box, m_def_cols, m_def_ctype);
    m_custom_cp->SetSize(FromDIP(60), FromDIP(25));
    m_custom_cp->SetMinSize(wxSize(FromDIP(60), FromDIP(25)));
    m_custom_cp->SetMaxSize(wxSize(FromDIP(60), FromDIP(25)));
    m_custom_cp->SetBorderColor(StateColor(std::pair<wxColour, int>(wxColour(238, 238, 238), StateColor::Normal)));
    set_automation_name(m_custom_cp, "Custom color picker");
    m_custom_cp->Bind(wxEVT_LEFT_DOWN, &ColorPickerPopup::on_custom_clr_picker, this);
    m_custom_cp->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {
        SetCursor(wxCURSOR_HAND);
    });
    m_custom_cp->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {
        SetCursor(wxCURSOR_ARROW);
    });

    m_ts_bitmap_custom = ScalableBitmap(this, "ts_custom_color_picker", 25);
    m_ts_stbitmap_custom = new wxStaticBitmap(m_custom_cp, wxID_ANY, m_ts_bitmap_custom.bmp());

    m_ts_stbitmap_custom->Bind(wxEVT_LEFT_DOWN, &ColorPickerPopup::on_custom_clr_picker, this);
    m_ts_stbitmap_custom->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {
        SetCursor(wxCURSOR_HAND);
        });
    m_ts_stbitmap_custom->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {
        SetCursor(wxCURSOR_ARROW);
        });

    auto sizer_custom = new wxBoxSizer(wxVERTICAL);
    m_custom_cp->SetSizer(sizer_custom);
    sizer_custom->Add(m_ts_stbitmap_custom, 0, wxEXPAND, 0);
    m_custom_cp->Layout();

    m_sizer_box->Add(0, 0, 0, wxTOP, FromDIP(10));
    m_sizer_box->Add(m_sizer_ams, 1, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(10));
    m_sizer_box->Add(m_ams_fg_sizer, 0, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(10));
    m_sizer_box->Add(m_sizer_other, 1, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(10));
    m_sizer_box->Add(m_other_fg_sizer, 0, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(10));
    m_sizer_box->Add(m_sizer_custom, 0, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(10));
    m_sizer_box->Add(m_custom_cp, 0, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(16));
    m_sizer_box->Add(0, 0, 0, wxTOP, FromDIP(10));


    m_def_color_box->SetSizer(m_sizer_box);
    m_def_color_box->Layout();
    m_def_color_box->Fit();

    m_sizer_main->Add(m_def_color_box, 0, wxALL | wxEXPAND, 10);
    SetSizerAndFit(m_sizer_main);
    Layout();
    Fit();

    Bind(wxEVT_PAINT, &ColorPickerPopup::paintEvent, this);
    wxGetApp().UpdateDarkUIWin(this);
}

std::optional<ColorSelection> ColorPickerPopup::ColorItem::picker_selection(bool allow_gradient) const
{
    if (colors.empty())
        return std::nullopt;
    if (colors.size() == 1) {
        const wxColour& color = colors.front();
        return ColorRGBA(color.Red(), color.Green(), color.Blue(), color.Alpha());
    }
    // ctype 0 is a gradient and 1 is co-extruded colors; both need firmware with manual multi-color support.
    const ColorPickerOptions options{allow_gradient, true, MAX_EDITABLE_COLORS};
    if ((ctype == 0 || ctype == 1) && options.supports_gradient(colors.size())) {
        ColorMulti multi{{}, ctype == 0};
        for (const wxColour& color : colors)
            multi.colors.emplace_back(color.Red(), color.Green(), color.Blue(), color.Alpha());
        return multi;
    }
    return std::nullopt;
}

ColorPickerPopup::ColorItem ColorPickerPopup::ColorItem::from_picker_selection(const ColorSelection& selection)
{
    ColorItem item;
    auto append = [&item](const ColorRGBA& color) {
        item.colors.emplace_back(static_cast<unsigned char>(std::lround(color.r() * 255.f)),
                                 static_cast<unsigned char>(std::lround(color.g() * 255.f)),
                                 static_cast<unsigned char>(std::lround(color.b() * 255.f)),
                                 static_cast<unsigned char>(std::lround(color.a() * 255.f)));
    };
    if (const auto* solid = std::get_if<ColorRGBA>(&selection)) {
        append(*solid);
    } else {
        const auto& multi = std::get<ColorMulti>(selection);
        for (const ColorRGBA& color : multi.colors)
            append(color);
        item.ctype = multi.gradient ? 0 : 1;
    }
    return item;
}

void ColorPickerPopup::on_custom_clr_picker(wxMouseEvent& /*event*/)
{
    const bool was_shown = IsShown();
    bool confirmed = false;
    std::optional<ColorItem> picker_color;
    {
        const ColorItem current{m_def_cols, m_def_ctype};
        const auto exact = current.picker_selection(m_allow_multi_color);
        const wxColour& first = m_def_cols.empty() ? m_def_col : m_def_cols.front();
        const ColorSelection initial = exact ? *exact : ColorSelection{ColorRGBA(first.Red(), first.Green(), first.Blue(), first.Alpha())};
        // Snapshot the custom control's anchor before releasing the transient popup grab.
        ColorPickerDialog dialog(GetParent(), initial, {m_allow_multi_color, true, MAX_EDITABLE_COLORS},
                                 !exact && m_def_cols.size() > 1, m_custom_cp);
        Dismiss();
        // Unchanged fallback seeds must not replace a multi-color or oversized selection.
        confirmed = dialog.ShowModal() == wxID_OK;
        if (confirmed && filament_color_picker_changed(initial, dialog.selection()))
            picker_color = ColorItem::from_picker_selection(*dialog.selection());
    } // Destroy the modal before restoring the first-level popup and its focus/grab.
    if (!picker_color) {
        if (was_shown && !confirmed) Popup();
        return;
    }

    const wxColour& primary = picker_color->colors.front();
    set_def_colour(primary, picker_color->colors, picker_color->ctype);
    wxCommandEvent evt(EVT_SELECTED_COLOR);
    const std::uint32_t packed = (std::uint32_t(primary.Red()) << 24) |
                                 (std::uint32_t(primary.Green()) << 16) |
                                 (std::uint32_t(primary.Blue()) << 8) | std::uint32_t(primary.Alpha());
    evt.SetInt(static_cast<int>(packed));
    wxPostEvent(GetParent(), evt);
}

void ColorPickerPopup::set_ams_colours(const std::vector<ColorItem>& ams)
{
    m_ams_fg_sizer->Clear(false);
    if (m_ams_color_pickers.size() > 0) {
        for (ColorPicker* col_pick:m_ams_color_pickers) {

            std::vector<ColorPicker*>::iterator iter = find(m_color_pickers.begin(), m_color_pickers.end(), col_pick);
            if (iter != m_color_pickers.end()) {
                col_pick->Hide();
                col_pick->Destroy();
                m_color_pickers.erase(iter);
            }
        }

        m_ams_color_pickers.clear();
    }


    m_ams_color_items = ams;
    for (const ColorItem& item : m_ams_color_items) {
        if (item.colors.empty()) continue;
        if (item.colors.size() > MAX_EDITABLE_COLORS || (!m_allow_multi_color && item.colors.size() > 1)) continue;

        auto cp = new ColorPicker(m_def_color_box, wxID_ANY, wxDefaultPosition, wxDefaultSize);
        cp->set_color(item.colors.front());
        cp->set_colors(item.colors);
        cp->ctype = item.colors.size() > 1 ? item.ctype : 2;
        cp->set_show_full(true);
        cp->set_selected(false);
        cp->SetBackgroundColour(StateColor::darkModeColorFor(wxColour(238,238,238)));
        set_swatch_automation_name(cp, cp->m_cols);
        m_color_pickers.push_back(cp);
        m_ams_color_pickers.push_back(cp);
        m_ams_fg_sizer->Add(cp, 0, wxALL, FromDIP(3));
        cp->Bind(wxEVT_LEFT_DOWN, [this, cp](auto& e) {
            set_def_colour(cp->m_colour, cp->m_cols, cp->ctype);

            wxCommandEvent evt(EVT_SELECTED_COLOR);
            unsigned long g_col = ((cp->m_colour.Red() & 0xff) << 24) + ((cp->m_colour.Green() & 0xff) << 16) + ((cp->m_colour.Blue() & 0xff) << 8) + (cp->m_colour.Alpha() & 0xff);
            evt.SetInt(g_col);
            wxPostEvent(GetParent(), evt);
        });
    }
    m_ams_fg_sizer->Layout();
    Layout();
    Fit();
}

void ColorPickerPopup::set_preset_colours(const std::vector<ColorItem>& preset_colors)
{
    m_other_fg_sizer->Clear(false);
    if (!m_preset_color_pickers.empty()) {
        for (ColorPicker* col_pick : m_preset_color_pickers) {
            auto iter = std::find(m_color_pickers.begin(), m_color_pickers.end(), col_pick);
            if (iter != m_color_pickers.end()) {
                col_pick->Hide();
                col_pick->Destroy();
                m_color_pickers.erase(iter);
            }
        }
        m_preset_color_pickers.clear();
    }

    for (const ColorItem& item : preset_colors) {
        if (item.colors.empty()) continue;
        if (item.colors.size() > MAX_EDITABLE_COLORS || (!m_allow_multi_color && item.colors.size() > 1)) continue;

        auto cp = new ColorPicker(m_def_color_box, wxID_ANY, wxDefaultPosition, wxDefaultSize);
        cp->set_color(item.colors.front());
        cp->set_colors(item.colors);
        cp->ctype = item.colors.size() > 1 ? item.ctype : 2;
        cp->set_show_full(true);
        cp->set_selected(false);
        cp->SetBackgroundColour(StateColor::darkModeColorFor(wxColour(238,238,238)));
        set_swatch_automation_name(cp, cp->m_cols);
        if (!item.name.empty()) {
            cp->SetToolTip(item.name);
        }

        m_color_pickers.push_back(cp);
        m_preset_color_pickers.push_back(cp);
        cp->Bind(wxEVT_LEFT_DOWN, [this, cp](auto& e) {
            set_def_colour(cp->m_colour, cp->m_cols, cp->ctype);

            wxCommandEvent evt(EVT_SELECTED_COLOR);
            unsigned long g_col = ((cp->m_colour.Red() & 0xff) << 24) + ((cp->m_colour.Green() & 0xff) << 16) + ((cp->m_colour.Blue() & 0xff) << 8) + (cp->m_colour.Alpha() & 0xff);
            evt.SetInt(g_col);
            wxPostEvent(GetParent(), evt);
        });
    }

    const bool show_default_colours = m_preset_color_pickers.empty();
    for (ColorPicker* cp : m_default_color_pickers) {
        cp->Show(show_default_colours);
    }
    for (ColorPicker* cp : (show_default_colours ? m_default_color_pickers : m_preset_color_pickers)) {
        m_other_fg_sizer->Add(cp, 0, wxALL, FromDIP(3));
    }

    m_other_fg_sizer->Layout();
    Layout();
    Fit();
}

void ColorPickerPopup::set_def_colour(wxColour col, std::vector<wxColour> cols, int ctype)
{
    m_def_col = col;
    if (cols.empty()) {
        cols.push_back(col);
    }
    m_def_cols = cols;
    m_def_ctype = m_def_cols.size() > 1 ? ctype : 2;

    for (ColorPicker* cp : m_color_pickers) {
        if (cp->m_selected) {
            cp->set_selected(false);
        }
    }

    for (ColorPicker* cp : m_color_pickers) {
        if (!cp->IsShown()) continue;
        if (cp->ctype == m_def_ctype && cp->m_cols == m_def_cols) {
            cp->set_selected(true);
            break;
        }
    }

    if (m_def_cols.size() == 1 && m_def_col.Alpha() == 0) {
        m_ts_stbitmap_custom->Show();
    }
    else {
        m_ts_stbitmap_custom->Hide();
        m_custom_cp->SetBackgroundColor(m_def_col);
    }
    // A different stop or color type can change while the representative first color stays the same.
    m_custom_cp->Refresh();

    Dismiss();
}

void ColorPickerPopup::paintEvent(wxPaintEvent& evt)
{
    wxPaintDC dc(this);
    dc.SetPen(wxColour(0xAC, 0xAC, 0xAC));
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    dc.DrawRoundedRectangle(0, 0, GetSize().x, GetSize().y, 0);
}

void ColorPickerPopup::OnDismiss() {}

bool ColorPickerPopup::ProcessLeftDown(wxMouseEvent& event) {
    return PopupWindow::ProcessLeftDown(event);
}

}} // namespace Slic3r::GUI
