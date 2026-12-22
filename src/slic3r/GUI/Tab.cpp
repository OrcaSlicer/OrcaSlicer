//#include "slic3r/Utils/Serial.hpp"
#include "Tab.hpp"
#include <cfloat>
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "DesignTokens.hpp"
#include "Typography.hpp"
#include "PresetHints.hpp"
#include "libslic3r/IMEXHelpers.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/BeltTransform.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PublishSettings.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

#include "Search.hpp"
#include "OG_CustomCtrl.hpp"

#include "libslic3r/Config.hpp"
#include <boost/any.hpp>
#include <vector>
#include <string>
#include <utility>
#include <cassert>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include <memory>
#include "slic3r/GUI/Field.hpp"
#include <map>
#include <set>
#include <optional>
#include <initializer_list>
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "libslic3r/Preset.hpp"
#include <boost/log/trivial.hpp>
#include <wx/anybutton.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <cstdint>
#include <iterator>
#include <functional>
#include "libslic3r/ParameterUtils.hpp"
#include <climits>
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include <cstring>
#include "slic3r/GUI/Widgets/Button.hpp"
#include <boost/algorithm/string/erase.hpp>
#include <cmath>
#include "libslic3r/enum_bitmask.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include <deque>
#include <exception>
#include <stdexcept>
#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/Point.hpp"
#include "slic3r/GUI/SettingsIndex.hpp"
#include "slic3r/GUI/Operations/Outcome.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <wx/app.h>
#include <wx/bookctrl.h>
#include <wx/arrstr.h>
#include <wx/button.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/window.h>
#include <wx/colour.h>
#include <wx/dataview.h>
#include <wx/dynarray.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>

#include <wx/bmpcbox.h>
#include <wx/bmpbuttn.h>
#include <wx/timer.h>
#include <wx/string.h>
#include <wx/treebase.h>
#include <wx/tglbtn.h>
#include <wx/treectrl.h>
#include <wx/imaglist.h>
#include <wx/settings.h>
#include <wx/filedlg.h>
#include <wx/menu.h>
#include <wx/stattext.h>
#include <wx/weakref.h>
#include <wx/textentry.h>
#include <wx/window.h>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/OptionsGroup.hpp"
#include "wxExtensions.hpp"
#include "PresetComboBoxes.hpp"
#include <wx/wupdlock.h>
#include <limits>

#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include "slic3r/Utils/PresetUpdater.hpp"
#include "slic3r/plugin/PluginConfig.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/host/PluginPrinterAssets.hpp"
#include "Plater.hpp"
#include "PartPlate.hpp"
#include "PlateEditingContext.hpp"
#include "ParamsDialog.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "UnsavedChangesDialog.hpp"
#include "SavePresetDialog.hpp"
#include "EditGCodeDialog.hpp"
#include "IMEXModesCtrl.hpp"
#include "MultiChoiceDialog.hpp"
#include "MsgDialog.hpp"
#include "Notebook.hpp"

#include "Widgets/ComboBox.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/MultiNozzleSync.hpp"
#include "Widgets/SwitchButton.hpp"
#include "Widgets/TabCtrl.hpp"
#include "Widgets/CheckBox.hpp"
#include "MarkdownTip.hpp"
#include "BedShapeDialog.hpp"
#include "libslic3r/GCode/Thumbnails.hpp"
#include "WipeTowerDialog.hpp"


#ifdef WIN32
	#include <commctrl.h>
#endif // WIN32

#include <algorithm>
#include <cstdlib>
#include <unordered_set>
#include "slic3r/GUI/GUI_Utils.hpp"

namespace Slic3r {

t_config_option_keys deep_diff(const ConfigBase &config_this, const ConfigBase &config_other, bool strict = true);

namespace GUI {

// Forward declaration for early use; the definition lives later in this translation unit.
static wxString short_nozzle_volume_name(const std::string& volume_name);

namespace
{
int mode_to_selection(ConfigOptionMode mode)
{
    return mode == comExpert ? 2 :
           mode == comAdvanced ? 1 :
           0;
}
wxColour resolve_modified_label_colour(bool prepare_sidebar)
{
    if (prepare_sidebar)
        return wxColour(DesignSystem::color_hex(DesignSystem::ColorRole::AccentInk, wxGetApp().dark_mode()));
    return wxGetApp().get_label_clr_modified();
}

// Keeps visibility and preset changes beside the settings they affect. Each tab
// owns its row so switching to object overrides never reparents live controls.
class SidebarProcessSummary final : public wxPanel
{
public:
    SidebarProcessSummary(wxWindow* parent, ScalableButton* reset)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL), m_reset(reset)
    {
        SetBackgroundColour(wxColour(DesignSystem::color_hex(DesignSystem::ColorRole::Surface, wxGetApp().dark_mode())));
        m_changes = new Label(this, wxEmptyString, wxST_ELLIPSIZE_END);
        m_modes = new Button(this, wxEmptyString);
        m_modes->SetToolTip(_L("Choose which settings to show"));
        m_modes->SetCenter(false);
        m_modes->SetIconRight();
        m_modes->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
            event.Skip();
            if (wxGetApp().get_mode() == comDevelop) return;
            wxMenu menu;
            const wxString labels[] = {_L("Simple"), _L("Advanced"), _L("Expert")};
            const ConfigOptionMode modes[] = {comSimple, comAdvanced, comExpert};
            for (int i = 0; i < 3; ++i) {
                const int id = wxWindow::NewControlId();
                menu.AppendRadioItem(id, labels[i]);
                menu.Check(id, wxGetApp().get_mode() == modes[i]);
                menu.Bind(wxEVT_MENU, [this, mode = modes[i]](wxCommandEvent&) {
                    CallAfter([mode]() { wxGetApp().save_mode(mode); });
                }, id);
            }
            m_modes->PopupMenu(&menu, wxPoint(0, m_modes->GetSize().y));
        });
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(m_changes, 1, wxALIGN_CENTER_VERTICAL);
        if (m_reset) {
            m_reset->Reparent(this);
            row->Add(m_reset, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(4));
        }
        row->Add(m_modes, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
        SetSizer(row);
        apply_style();
        set_change_count(0);
    }

    // An independent plate counts the settings that differ from what it inherits.
    void set_change_count(std::size_t count, bool inherited = false)
    {
        if (m_reset) {
            const wxString text = inherited ? (count == 0 ? _L("No plate changes") : format_wxstr(
                _L_PLURAL("%1% plate change", "%1% plate changes", count), count)) :
                count == 0 ? _L("Matches preset") : format_wxstr(
                _L_PLURAL("%1% change from preset", "%1% changes from preset", count), count);
            m_changes->SetLabel(text);
            m_changes->SetToolTip(text);
            m_reset->Show(count != 0);
        }
        Layout();
    }

    void sync_mode()
    {
        const auto mode = wxGetApp().get_mode();
        m_modes->SetLabel(mode == comDevelop ? _L("Developer") : mode == comExpert ? _L("Expert") :
                          mode == comAdvanced ? _L("Advanced") : _L("Simple"));
        m_modes->Enable(mode != comDevelop);
        Layout();
    }

    void apply_style()
    {
        using namespace DesignSystem;
        const bool dark = wxGetApp().dark_mode();
        const wxColour surface(color_hex(ColorRole::Surface, dark));
        const wxColour muted(color_hex(ColorRole::InkMuted, dark));
        SetBackgroundColour(surface);
        m_changes->SetFont(font(TypeStyle::Caption));
        m_changes->SetForegroundColour(muted);
        m_changes->SetMinSize(wxSize(FromDIP(40), -1));
        m_modes->SetFont(font(TypeStyle::Label));
        m_modes->SetBackgroundColour(surface);
        m_modes->SetBackgroundColor(StateColor::resolved(StateColor(
            std::make_pair(wxColour(color_hex(ColorRole::SurfaceHover, dark)), int(StateColor::Hovered)),
            std::make_pair(wxColour(color_hex(ColorRole::Field, dark)), int(StateColor::Normal)))));
        m_modes->SetBorderColor(StateColor::resolved(StateColor(
            std::make_pair(wxColour(color_hex(ColorRole::Focus, dark)), int(StateColor::Focused)),
            std::make_pair(wxColour(color_hex(ColorRole::LineControl, dark)), int(StateColor::Normal)))));
        m_modes->SetTextColor(StateColor::resolved(StateColor(
            std::make_pair(wxColour(color_hex(ColorRole::InkDisabled, dark)), int(StateColor::Disabled)),
            std::make_pair(wxColour(color_hex(ColorRole::Ink, dark)), int(StateColor::Normal)))));
        m_modes->SetCornerRadius(FromDIP(radius_sm));
        m_modes->SetPaddingSize(FromDIP(wxSize(10, 4)));
        m_modes->SetMinSize(wxSize(-1, FromDIP(control_md)));
        wxBitmap chevron = create_scaled_bitmap(resources_dir() + "/design-system/icons/chevron-down", this, 12);
        wxImage image = chevron.ConvertToImage();
        image.SetRGB(wxRect(0, 0, image.GetWidth(), image.GetHeight()), muted.Red(), muted.Green(), muted.Blue());
        wxBitmap tinted(image);
        tinted.SetScaleFactor(chevron.GetScaleFactor());
        m_modes->SetIcon(tinted);
        m_modes->SetMinSize(FromDIP(wxSize(112, control_md)));
        if (m_reset) m_reset->SetMinSize(FromDIP(wxSize(20, 24)));
        sync_mode();
    }

private:
    wxStaticText* m_changes;
    ScalableButton* m_reset;
    Button* m_modes;
};

SidebarProcessSummary* process_summary(Tab* tab)
{
    for (auto* child : tab->GetChildren())
        if (auto* summary = dynamic_cast<SidebarProcessSummary*>(child)) return summary;
    return nullptr;
}

// The label the Filament tab's variant switch shows for one variant string
// ("Direct Drive High Flow" -> "Direct Drive HF").
wxString filament_variant_label(const std::string& variant)
{
    std::string drive, nozzle;

    static std::vector<std::string> known_nozzle_types;
    if (known_nozzle_types.empty()) {
        for (auto nvt : get_valid_nozzle_volume_type()) {
            known_nozzle_types.push_back(get_nozzle_volume_type_string(nvt));
        }
        std::sort(known_nozzle_types.begin(), known_nozzle_types.end(),
            [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    }
    bool found = false;
    for (const auto& nozzle_type : known_nozzle_types) {
        if (variant.size() > nozzle_type.size() &&
            variant.substr(variant.size() - nozzle_type.size()) == nozzle_type &&
            variant[variant.size() - nozzle_type.size() - 1] == ' ') {
            drive = variant.substr(0, variant.size() - nozzle_type.size() - 1);
            nozzle = nozzle_type;
            found = true;
            break;
        }
    }
    if (!found) {
        size_t pos = variant.rfind(' ');
        if (pos != std::string::npos) {
            drive = variant.substr(0, pos);
            nozzle = variant.substr(pos + 1);
        } else {
            drive = variant;
            nozzle = "";
        }
    }
    return wxString::Format("%s %s", _L(drive), short_nozzle_volume_name(nozzle));
}
}

#define DISABLE_UNDO_SYS

// Forward declaration for early use; definitions live later in this translation unit.
static void validate_custom_gcode_cb(Tab* tab, const wxString& title, const t_config_option_key& opt_key, const boost::any& value);

static const std::vector<std::string> plate_keys = { "curr_bed_type", "skirt_start_angle", "first_layer_print_sequence", "first_layer_sequence_choice", "other_layers_print_sequence", "other_layers_sequence_choice", "print_sequence", "spiral_mode", "use_nonplanar_layers" };

static std::pair<std::string, std::string> extruder_variant_keys[]{
    {},                                                  // invalid
    {"print_extruder_id", "print_extruder_variant"},     // Preset::TYPE_PRINT
    {},                                                  // invalid
    {"", "filament_extruder_variant"},                   // Preset::TYPE_FILAMENT filament don't use id anymore
    {},                                                  // invalid
    {"printer_extruder_id", "printer_extruder_variant"}, // Preset::TYPE_PRINTER
};

void Tab::Highlighter::set_timer_owner(wxEvtHandler* owner, int timerid/* = wxID_ANY*/)
{
    m_timer.SetOwner(owner, timerid);
}

void Tab::Highlighter::init(std::pair<OG_CustomCtrl*, bool*> params)
{
    if (m_timer.IsRunning())
        invalidate();
    if (!params.first || !params.second)
        return;

    m_timer.Start(300, false);

    m_custom_ctrl = params.first;
    m_show_blink_ptr = params.second;

    *m_show_blink_ptr = true;
    m_custom_ctrl->Refresh();
}

void Tab::Highlighter::invalidate()
{
    m_timer.Stop();

    if (m_custom_ctrl && m_show_blink_ptr) {
        *m_show_blink_ptr = false;
        m_custom_ctrl->Refresh();
        m_show_blink_ptr = nullptr;
        m_custom_ctrl = nullptr;
    }

    m_blink_counter = 0;
}

void Tab::Highlighter::blink()
{
    if (m_custom_ctrl && m_show_blink_ptr) {
        *m_show_blink_ptr = !*m_show_blink_ptr;
        m_custom_ctrl->Refresh();
    }
    else
        return;

    if ((++m_blink_counter) == 11)
        invalidate();
}

//BBS: GUI refactor
Tab::Tab(ParamsPanel* parent, const wxString& title, Preset::Type type, bool register_in_app) :
    m_parent(parent), m_title(title), m_type(type)
{
    Create(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBK_LEFT | wxTAB_TRAVERSAL/*, name*/);
    this->SetFont(Slic3r::GUI::wxGetApp().normal_font());

    wxGetApp().UpdateDarkUI(this);
    SetBackgroundColour(*wxWHITE);

    m_compatible_printers.type			= Preset::TYPE_PRINTER;
    m_compatible_printers.key_list		= "compatible_printers";
    m_compatible_printers.key_condition	= "compatible_printers_condition";
    //m_compatible_printers.dialog_title  = _L("Compatible printers");
    //m_compatible_printers.dialog_label  = _L("Select the printers this profile is compatible with.");

    m_compatible_prints.type			= Preset::TYPE_PRINT;
    m_compatible_prints.key_list 		= "compatible_prints";
    m_compatible_prints.key_condition	= "compatible_prints_condition";
    //m_compatible_prints.dialog_title 	= _L("Compatible print profiles");
    //m_compatible_prints.dialog_label 	= _L("Select the print profiles this profile is compatible with.");

    // A publish tab is hosted by the dialog, so it never enters the app's list: detaching it after
    // construction would leave a window in which the app sees a tab it must not touch.
    if (register_in_app)
        wxGetApp().tabs_list.push_back(this);

    m_em_unit = em_unit(m_parent); //wxGetApp().em_unit();

    m_config_manipulation = get_config_manipulation();

    Bind(wxEVT_SIZE, ([](wxSizeEvent &evt) {
        //for (auto page : m_pages)
        //    if (! page.get()->IsShown())
        //        page->layout_valid = false;
        evt.Skip();
    }));

    m_highlighter.set_timer_owner(this, 0);
    this->Bind(wxEVT_TIMER, [this](wxTimerEvent&)
    {
        m_highlighter.blink();
    });
}

void Tab::set_type()
{
    if (m_name == PRESET_PRINT_NAME)              { m_type = Slic3r::Preset::TYPE_PRINT; }
    else if (m_name == "sla_print")     { m_type = Slic3r::Preset::TYPE_SLA_PRINT; }
    else if (m_name == PRESET_FILAMENT_NAME)      { m_type = Slic3r::Preset::TYPE_FILAMENT; }
    else if (m_name == "sla_material")  { m_type = Slic3r::Preset::TYPE_SLA_MATERIAL; }
    else if (m_name == PRESET_PRINTER_NAME)       { m_type = Slic3r::Preset::TYPE_PRINTER; }
    else                                { m_type = Slic3r::Preset::TYPE_INVALID; assert(false); }
}

// The page strip: tree control, icon list and the page switch handler.
void Tab::create_page_tree()
{
    m_tabctrl = new TabCtrl(this, wxID_ANY, wxDefaultPosition, wxSize(20 * m_em_unit, -1),
        wxTR_NO_BUTTONS | wxTR_HIDE_ROOT | wxTR_SINGLE | wxTR_NO_LINES | wxBORDER_NONE | wxWANTS_CHARS | wxTR_FULL_ROW_HIGHLIGHT);
    m_tabctrl->Bind(wxEVT_RIGHT_DOWN, [](auto &e) {}); // disable right select
    m_tabctrl->SetFont(Label::Body_14);
    const int img_sz = int(32 * em_unit(this) * 0.1f + 0.5f);
    m_icons = new wxImageList(img_sz, img_sz, false, 1);
    // Index of the last icon inserted into $self->{icons}.
    m_icon_count = -1;
    m_tabctrl->AssignImageList(m_icons);
    wxGetApp().UpdateDarkUI(m_tabctrl);

    // Delay processing of the following handler until the message queue is flushed.
    // This helps to process all the cursor key events on Windows in the tree control,
    // so that the cursor jumps to the last item.
    // BBS: bold selection
    m_tabctrl->Bind(wxEVT_TAB_SEL_CHANGING, [this](wxCommandEvent& event) {
        const auto sel_item = m_tabctrl->GetSelection();
        m_tabctrl->SetItemBold(sel_item, false);
        });
    m_tabctrl->Bind(wxEVT_TAB_SEL_CHANGED, [this](wxCommandEvent& event) {
#ifdef __linux__
        // On Linux a text field on the old page gets its kill-focus event only if the focus moves off it first.
        if (dynamic_cast<wxTextEntryBase*>(wxWindow::FindFocus()) != nullptr)
            m_tabctrl->SetFocus();
#endif
            if (!m_disable_tree_sel_changed_event && !m_pages.empty()) {
                if (m_page_switch_running)
                    m_page_switch_planned = true;
                else {
                    m_page_switch_running = true;
                    do {
                        m_page_switch_planned = false;
                        m_tabctrl->Update();
                    } while (this->tree_sel_change_delayed(event));
                    m_page_switch_running = false;
                }
            }
        });

    m_tabctrl->Bind(wxEVT_KEY_DOWN, &Tab::OnKeyDown, this);

    m_main_sizer->Add(m_tabctrl, 0, wxEXPAND | wxALL, 0 );
}

// The extruder / nozzle-variant switch row shown above the pages.
void Tab::create_variant_switch()
{
    // The copy button, in a box whose tooltip shows while the button is disabled.
    auto create_extruder_sync = [this]() {
        m_extruder_sync_box = new wxPanel(this, wxID_ANY);
        m_extruder_sync_box->SetBackgroundColour(GetBackgroundColour());
        m_extruder_sync_box->SetToolTip(_L("Synchronization of different extruder drives or nozzle volume types is not supported."));
        m_extruder_sync = nullptr;
        add_scaled_button(m_extruder_sync_box, &m_extruder_sync, "extruder_sync");
        m_extruder_sync->SetToolTip(_L("Synchronize the modification of parameters to the corresponding parameters of another extruder."));
        m_extruder_sync->Bind(wxEVT_BUTTON, [this](auto &evt) {
            evt.Skip();
            sync_excluder();
        });
        auto sync_box_sizer = new wxBoxSizer(wxHORIZONTAL);
        sync_box_sizer->Add(m_extruder_sync, 1, wxEXPAND);
        m_extruder_sync_box->SetSizer(sync_box_sizer);
    };

    if (dynamic_cast<TabPrinter *>(this) || dynamic_cast<TabPrint *>(this)) {
        m_extruder_switch = new MultiSwitchButton(this);
        m_extruder_switch->SetFont(Label::Body_11);
        m_extruder_switch->SetFitToOptions(!is_prepare_sidebar());
        m_extruder_switch->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, [this](auto &evt) {
            evt.Skip();
            int selection = evt.GetInt();

            int extruder_id;
            NozzleVolumeType nozzle_type;
            parse_extruder_selection(selection, extruder_id, nozzle_type);
            int extruder_count = m_preset_bundle->get_printer_extruder_count();
            m_actual_nozzle_volumes.resize(extruder_count, NozzleVolumeType::nvtStandard);
            if (extruder_id >= 0 && extruder_id < m_preset_bundle->get_printer_extruder_count())
                m_actual_nozzle_volumes[extruder_id] = nozzle_type;

            switch_excluder(extruder_id);
            if (m_on_variant_changed)
                m_on_variant_changed(selection);
        });
        create_extruder_sync();

        ScalableButton* icon = nullptr;
        add_scaled_button(this, &icon, "multi_extruder");
        icon->SetToolTip(_L("Parameters with this icon can be configured per nozzle."));

        m_variant_sizer  = new wxBoxSizer(wxHORIZONTAL);
        auto right_sizer = new wxBoxSizer(wxHORIZONTAL);
        auto left_sizer  = new wxBoxSizer(wxHORIZONTAL);

        m_variant_sizer->Add(left_sizer, 0, wxALIGN_CENTER);
        if (!is_prepare_sidebar()) m_variant_sizer->AddStretchSpacer(1);
        // A sidebar gives the segmented control the available width. Larger nozzle
        // palettes still scroll through the existing switch instead of clipping.
        m_variant_sizer->Add(m_extruder_switch, 1, is_prepare_sidebar() ? (wxEXPAND | wxALIGN_CENTER_VERTICAL) : wxALIGN_CENTER, 0);
        if (!is_prepare_sidebar()) m_variant_sizer->AddStretchSpacer(1);
        m_variant_sizer->Add(right_sizer, 0, wxALIGN_CENTER);
        if (is_prepare_sidebar()) {
            icon->Hide();
            auto* label = new Label(this, _L("Toolhead"));
            label->SetFont(DesignSystem::font(DesignSystem::TypeStyle::Caption));
            left_sizer->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(8));
        } else {
            left_sizer->Add(icon, 0, wxALIGN_CENTER | wxLEFT, m_em_unit);
        }
        right_sizer->Add(m_extruder_sync_box, 0, wxALIGN_CENTER | wxRIGHT, m_em_unit);

        m_main_sizer->Add(m_variant_sizer, 0, wxEXPAND | wxTOP, m_em_unit);
    } else if (dynamic_cast<TabFilament *>(this)) {
        m_variant_combo = new MultiSwitchButton(this);
        m_variant_combo->SetFont(Label::Body_11);
        m_variant_combo->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, [this](auto &evt) {
            evt.Skip();
            const int selection = evt.GetInt();
            switch_excluder(selection);
            reload_config();
            update_changed_ui();
            toggle_options();
            if (m_active_page)
                m_active_page->update_visibility(m_mode, true);
            m_page_view->GetParent()->Layout();
            if (m_on_variant_changed)
                m_on_variant_changed(selection);
        });

        ScalableButton* icon = nullptr;
        add_scaled_button(this, &icon, "multi_extruder");
        icon->SetToolTip(_L("Parameters with this icon can be configured per nozzle."));
        create_extruder_sync();

        wxBoxSizer *top_sizer = new wxBoxSizer(wxHORIZONTAL);
        top_sizer->Add(icon,            0, wxALIGN_CENTER_VERTICAL);
        top_sizer->Add(m_variant_combo, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(2));
        top_sizer->AddStretchSpacer(1);
        top_sizer->Add(m_extruder_sync_box, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, m_em_unit);

        m_variant_sizer = new wxBoxSizer(wxVERTICAL);
        m_variant_sizer->Add(top_sizer, 0, wxEXPAND | wxLEFT, m_em_unit);

        m_main_sizer->Add(m_variant_sizer, 0, wxEXPAND | wxTOP, m_em_unit);
    }
}

// sub new
//BBS: GUI refactor, change tab to fit into ParamsPanel
void Tab::create_preset_tab()
{
//move to ParamsPanel
/*#ifdef __WINDOWS__
    SetDoubleBuffered(true);
#endif //__WINDOWS__*/
    auto panel = this;

    m_preset_bundle = wxGetApp().preset_bundle;

    // Vertical sizer to hold the choice menu and the rest of the page.
/*#ifdef __WXOSX__
    auto  *main_sizer = new wxBoxSizer(wxVERTICAL);
    main_sizer->SetSizeHints(this);
    this->SetSizer(main_sizer);

    // Create additional panel to Fit() it from OnActivate()
    // It's needed for tooltip showing on OSX
    m_tmp_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBK_LEFT | wxTAB_TRAVERSAL);
    auto panel = m_tmp_panel;
    auto  sizer = new wxBoxSizer(wxVERTICAL);
    m_tmp_panel->SetSizer(sizer);
    m_tmp_panel->Layout();

    main_sizer->Add(m_tmp_panel, 1, wxEXPAND | wxALL, 0);
#else
    Tab *panel = this;
    auto  *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->SetSizeHints(panel);
    panel->SetSizer(sizer);
#endif //__WXOSX__*/

    // BBS: model config
    if (m_type < Preset::TYPE_COUNT) {
        // preset chooser
        m_presets_choice = new TabPresetComboBox(panel, m_type);
        // m_presets_choice->SetFont(Label::Body_10); // BBS
        m_presets_choice->set_selection_changed_function([this](int selection) {
            if (!m_presets_choice->selection_is_changed_according_to_physical_printers())
            {
                if (m_type == Preset::TYPE_PRINTER && !m_presets_choice->is_selected_physical_printer())
                    m_preset_bundle->physical_printers.unselect_printer();

                // select preset — prefer stored internal name to avoid alias collisions
                wxString stored_name = m_presets_choice->GetItemAlias(selection);
                std::string preset_name;
                if (!stored_name.empty()) {
                    preset_name = Preset::remove_suffix_modified(stored_name.ToUTF8().data());
                } else {
                    std::string selected_label = Preset::remove_suffix_modified(
                        m_presets_choice->GetString(selection).ToUTF8().data());
                    preset_name = m_preset_bundle->get_preset_name_by_alias(m_type, selected_label);
                }
                select_preset(preset_name);
            }
        });
    }

    auto color = wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW);

    //buttons
    m_scaled_buttons.reserve(6);
    m_scaled_bitmaps.reserve(4);

    m_top_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize);
    // BBS: open this tab by select first
    m_top_panel->SetBackgroundColour(*wxWHITE);
    m_top_panel->Bind(wxEVT_LEFT_UP, [this](auto & e) {
        restore_last_select_item();
    });

    //add_scaled_button(panel, &m_btn_compare_preset, "compare");
    add_scaled_button(m_top_panel, &m_btn_save_preset, "save");
    add_scaled_button(m_top_panel, &m_btn_delete_preset, "cross");
    //if (m_type == Preset::Type::TYPE_PRINTER)
    //    add_scaled_button(panel, &m_btn_edit_ph_printer, "cog");

    m_show_incompatible_presets = false;
    add_scaled_bitmap(this, m_bmp_show_incompatible_presets, "flag_red");
    add_scaled_bitmap(this, m_bmp_hide_incompatible_presets, "flag_green");

    //add_scaled_button(panel, &m_btn_hide_incompatible_presets, m_bmp_hide_incompatible_presets.name());

    //m_btn_compare_preset->SetToolTip(_L("Compare presets"));
    // TRN "Save current Settings"
    m_btn_save_preset->SetToolTip(wxString::Format(_L("Save current %s"), m_title));
    m_btn_delete_preset->SetToolTip(_(L("Delete this preset")));
    m_btn_delete_preset->Hide();

    /*add_scaled_button(panel, &m_question_btn, "question");
    m_question_btn->SetToolTip(_(L("Hover the cursor over buttons to find more information\n"
                                   "or click this button.")));

    add_scaled_button(panel, &m_search_btn, "search");
    m_search_btn->SetToolTip(format_wxstr(_L("Search in settings [%1%]"), _L("Ctrl+") + "F"));*/

    // Bitmaps to be shown on the "Revert to system" aka "Lock to system" button next to each input field.
    add_scaled_bitmap(this, m_bmp_value_lock  , "unlock_normal");
    add_scaled_bitmap(this, m_bmp_value_unlock, "lock_normal");
    m_bmp_non_system = &m_bmp_white_bullet;
    // Bitmaps to be shown on the "Undo user changes" button next to each input field.
    add_scaled_bitmap(this, m_bmp_value_revert, "undo");
    add_scaled_bitmap(this, m_bmp_white_bullet, "dot");
    // Bitmap to be shown on the "edit" button before to each editable input field.
    add_scaled_bitmap(this, m_bmp_edit_value, "edit");

    set_tooltips_text();

    add_scaled_button(m_top_panel, &m_undo_btn,        m_bmp_white_bullet.name());
    //add_scaled_button(m_top_panel, &m_undo_to_sys_btn, m_bmp_white_bullet.name());
    add_scaled_button(m_top_panel, &m_btn_search,      "search");
    m_btn_search->SetToolTip(_L("Search in preset"));

    //search input
    m_search_item = new StaticBox(m_top_panel);
    StateColor box_colour(std::pair<wxColour, int>(*wxWHITE, StateColor::Normal));
    StateColor box_border_colour(std::pair<wxColour, int>(wxColour("#009688"), StateColor::Normal)); // ORCA match border color with other input/combo boxes

    m_search_item->SetBackgroundColor(box_colour);
    m_search_item->SetBorderColor(box_border_colour);
    m_search_item->SetCornerRadius(5);


    //StateColor::darkModeColorFor(wxColour(238, 238, 238)), wxDefaultPosition, wxSize(m_top_panel->GetSize().GetWidth(), 3 * wxGetApp().em_unit()), 8);
    auto search_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_search_input = new TextInput(m_search_item, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0 | wxBORDER_NONE);
    m_search_input->SetBackgroundColour(wxColour(238, 238, 238));
    m_search_input->SetForegroundColour(wxColour(43, 52, 54));
    m_search_input->SetFont(wxGetApp().bold_font());
    m_search_input->SetIcon(*BitmapCache().load_svg("search", FromDIP(16), FromDIP(16)));
    m_search_input->GetTextCtrl()->SetHint(_L("Search in preset") + dots);
    search_sizer->Add(new wxWindow(m_search_item, wxID_ANY, wxDefaultPosition, wxSize(0, 0)), 0, wxEXPAND|wxLEFT|wxRIGHT, FromDIP(2));
    search_sizer->Add(m_search_input, 1, wxEXPAND | wxALL, FromDIP(2));
    //bbl for linux
    //search_sizer->Add(new wxWindow(m_search_input, wxID_ANY, wxDefaultPosition, wxSize(0, 0)), 0, wxEXPAND | wxLEFT, 16);


     m_search_item->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &e) {
        m_search_input->SetFocus();
    });

    m_search_input->Bind(wxCUSTOMEVT_EXIT_SEARCH, [this](wxCommandEvent &) {
         Freeze();
        if (m_presets_choice) m_presets_choice->Show();

        m_btn_save_preset->Show();
        if (is_prepare_sidebar()) update_btns_enabling();
        else m_btn_delete_preset->Show();
        if (!is_prepare_sidebar()) m_undo_btn->Show();
        m_btn_search->Show();
        m_search_item->Hide();

        m_search_item->Refresh();
        m_search_item->Update();
        m_search_item->Layout();

        this->GetParent()->Refresh();
        this->GetParent()->Update();
        this->GetParent()->Layout();
        Thaw();
    });

    m_search_item->SetSizer(search_sizer);
    m_search_item->Layout();
    search_sizer->Fit(m_search_item);

    m_search_item->Hide();
    //m_btn_search->SetId(wxID_FIND_PROCESS);

    m_btn_search->Bind(
        wxEVT_BUTTON,
        [this](wxCommandEvent &) {
         Freeze();
         if (m_presets_choice)
             m_presets_choice->Hide();

         m_btn_save_preset->Hide();
         m_btn_delete_preset->Hide(); // ORCA: fixes delete preset button visible while search box focused
         if (!is_prepare_sidebar()) m_undo_btn->Hide();
         m_btn_search->Hide();
         m_search_item->Show();

         this->GetParent()->Refresh();
         this->GetParent()->Update();
         this->GetParent()->Layout();

         wxGetApp().plater()->search(false, m_type, m_top_panel->GetParent(), m_search_input, m_btn_search);
         Thaw();

        });

    m_undo_btn->Bind(wxEVT_BUTTON, ([this](wxCommandEvent&) { on_roll_back_value(); }));
    //m_undo_to_sys_btn->Bind(wxEVT_BUTTON, ([this](wxCommandEvent&) { on_roll_back_value(true); }));
    /* m_search_btn->Bind(wxEVT_BUTTON, [](wxCommandEvent&) { wxGetApp().plater()->search(false); });*/

    // Colors for ui "decoration"
    m_sys_label_clr			= wxGetApp().get_label_clr_sys();
    m_modified_label_clr	= resolve_modified_label_colour(is_prepare_sidebar());
    m_default_text_clr      = wxGetApp().get_label_clr_default();

    m_main_sizer = new wxBoxSizer( wxVERTICAL );
    m_top_sizer = new wxBoxSizer( wxHORIZONTAL );

    if (!is_prepare_sidebar())
        m_top_sizer->Add(m_undo_btn, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(SidebarProps::ContentMargin()));
    // BBS: model config
    if (m_presets_choice) {
        m_presets_choice->Reparent(m_top_panel);
        m_top_sizer->Add(m_presets_choice, 1, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(is_prepare_sidebar() ? 12 : SidebarProps::ElementSpacing()));
    } else {
        m_top_sizer->AddSpacer(FromDIP(SidebarProps::ElementSpacing()));
        m_top_sizer->AddStretchSpacer(1);
    }

#ifndef DISABLE_UNDO_SYS
    m_top_sizer->Add(m_undo_to_sys_btn, 0, wxALIGN_CENTER_VERTICAL);
    m_top_sizer->AddSpacer(FromDIP(SidebarProps::IconSpacing()));
#endif
    m_top_sizer->Add(m_btn_save_preset  , 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(SidebarProps::IconSpacing()));
    m_top_sizer->Add(m_btn_delete_preset, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(SidebarProps::IconSpacing()));
    m_top_sizer->Add(m_btn_search       , 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(SidebarProps::WideSpacing()));
    m_top_sizer->Add(m_search_item      , 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(SidebarProps::ContentMargin()));

    if (dynamic_cast<TabPrint*>(this) == nullptr) {
        m_mode_icon = new ScalableButton(m_top_panel, wxID_ANY, "advanced"); // ORCA
        m_mode_icon->SetToolTip(_L("Cycle settings visibility"));
        m_mode_icon->Bind(wxEVT_BUTTON, [this](wxCommandEvent e) {
            if (wxGetApp().get_mode() == comDevelop || m_mode_view == nullptr)
                return; // prevent change on dev mode

            const int selection = m_mode_view->GetSelection();
            m_mode_view->SelectAndNotify((selection + 1) % 3);
        });
        m_top_sizer->Add(m_mode_icon, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(SidebarProps::WideSpacing()));
        m_mode_view = new ModeSwitchButton(m_top_panel);
        if (wxGetApp().get_mode() == comDevelop) {
            m_mode_view->SetSelection(mode_to_selection(comExpert));
            m_mode_view->Enable(false);
        } else {
            m_mode_view->SetSelection(mode_to_selection(wxGetApp().get_saved_mode()));
        }
        m_top_sizer->AddSpacer(FromDIP(SidebarProps::ElementSpacing()));
        m_top_sizer->Add( m_mode_view, 0, wxALIGN_CENTER_VERTICAL);
    }

    m_top_sizer->AddSpacer(FromDIP(SidebarProps::ContentMargin()));

    m_top_sizer->SetMinSize(-1, 3 * m_em_unit);
    m_top_panel->SetSizer(m_top_sizer);
    if (m_presets_choice)
        m_main_sizer->Add(m_top_panel, 0, wxEXPAND | wxUP | wxDOWN, FromDIP(SidebarProps::ContentMarginV()));
    else
        m_top_panel->Hide();

    if (is_prepare_sidebar()) {
        auto* summary = new SidebarProcessSummary(this, m_presets_choice ? m_undo_btn : nullptr);
        m_main_sizer->Add(summary, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    }

    create_page_tree();
    create_variant_switch();

    this->SetSizer(m_main_sizer);
    //this->Layout();
    m_page_view = m_parent->get_paged_view();

    // Initialize the page.
/*#ifdef __WXOSX__
    auto page_parent = m_tmp_panel;
#else
    auto page_parent = this;
#endif

    m_page_view = new wxScrolledWindow(page_parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_page_sizer = new wxBoxSizer(wxVERTICAL);
    m_page_view->SetSizer(m_page_sizer);
    m_page_view->SetScrollbars(1, 20, 1, 2);
    m_hsizer->Add(m_page_view, 1, wxEXPAND | wxLEFT, 5);*/

    //m_btn_compare_preset->Bind(wxEVT_BUTTON, ([this](wxCommandEvent e) { compare_preset(); }));
    m_btn_save_preset->Bind(wxEVT_BUTTON, ([this](wxCommandEvent& e) { save_preset(); }));
    m_btn_delete_preset->Bind(wxEVT_BUTTON, ([this](wxCommandEvent& e) { delete_preset(); }));
    /*m_btn_hide_incompatible_presets->Bind(wxEVT_BUTTON, ([this](wxCommandEvent e) {
        toggle_show_hide_incompatible();
    }));

    if (m_btn_edit_ph_printer)
        m_btn_edit_ph_printer->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) {
            if (m_preset_bundle->physical_printers.has_selection())
                m_presets_choice->edit_physical_printer();
            else
                m_presets_choice->add_physical_printer();
        });*/

    // Initialize the DynamicPrintConfig by default keys/values.
    build();

    // ys_FIXME: Following should not be needed, the function will be called later
    // (update_mode->update_visibility->rebuild_page_tree). This does not work, during the
    // second call of rebuild_page_tree m_tabctrl->GetFirstVisibleItem(); returns zero
    // for some unknown reason (and the page is not refreshed until user does a selection).
    rebuild_page_tree();

    m_completed = true;
    apply_sidebar_style();
}

// Minimal construction path for a dialog-hosted tab: no preset combo, save/delete, mode switch
// or compatibility bar, and no registration in the app's tab list.
void Tab::create_publish_tab(const DynamicPrintConfig &config, const DynamicPrintConfig &saved)
{
    m_preset_bundle = wxGetApp().preset_bundle;
    m_publish_host  = true;
    m_mode          = comDevelop;
    m_opt_status_value = osInitValue | osSystemValue;
    m_is_default_preset = true;

    if (PresetCollection *presets = publish_presets()) {
        // Start from the type's full default config, so optional keys (e.g. compatible_printers)
        // exist even when the seed config leaves them out. The selected preset is the saved
        // baseline the tab compares against; the edited copy carries the current values, so a
        // setting the author changed before opening the dialog still shows its revert icon.
        const DynamicPrintConfig &baseline = saved.empty() ? config : saved;
        DynamicPrintConfig        saved_cfg = presets->default_preset().config;
        saved_cfg.apply(baseline);
        presets->get_selected_preset().config = saved_cfg;
        presets->get_edited_preset().config   = saved_cfg;
        presets->update_saved_preset_from_current_preset();
        if (!saved.empty()) {
            DynamicPrintConfig working = presets->default_preset().config;
            working.apply(config);
            presets->get_edited_preset().config = working;
        }
    }

    m_sys_label_clr      = wxGetApp().get_label_clr_sys();
    m_modified_label_clr = wxGetApp().get_label_clr_modified();
    m_default_text_clr   = wxGetApp().get_label_clr_default();
    add_scaled_bitmap(this, m_bmp_value_lock,   "unlock_normal");
    add_scaled_bitmap(this, m_bmp_value_unlock, "lock_normal");
    add_scaled_bitmap(this, m_bmp_value_revert, "undo");
    add_scaled_bitmap(this, m_bmp_white_bullet, "dot");
    add_scaled_bitmap(this, m_bmp_edit_value,   "edit");
    set_tooltips_text();

    m_main_sizer = new wxBoxSizer(wxVERTICAL);
    create_page_tree();
    create_variant_switch();

    SetSizer(m_main_sizer);
    m_page_view = m_parent->get_paged_view();

    build();
    init_options_list();
    update_extruder_variants();
    rebuild_page_tree();
    // Values are visible but not editable: the dialog enables a checked row's fields, whose edits
    // then land in this tab's private preset and run the Tab's own rules.
    set_publish_fields_enabled(false);
    // Seed the revert-to-saved icons: the private preset's saved copy is the config this tab opened
    // with, so a row that differs from it shows the Tab's reset icon.
    update_dirty();

    adopt_publish_host_theme();

    m_completed = true;
}

// The host dialog themes its children once, when it is built; a tab it builds again after that
// would keep the Tab's own white and paint a white band around its variant switch in dark mode.
// Take the host's background and run the same recursive pass the dialog applies to its children.
void Tab::adopt_publish_host_theme()
{
    if (!is_publish_host())
        return;

    const wxColour bg = m_parent != nullptr ? m_parent->GetBackgroundColour() : GetBackgroundColour();
    SetBackgroundColour(bg);
    if (m_extruder_sync_box != nullptr)
        m_extruder_sync_box->SetBackgroundColour(bg);
    if (m_extruder_switch != nullptr)
        m_extruder_switch->SetBackgroundColour(bg);
    if (m_variant_combo != nullptr)
        m_variant_combo->SetBackgroundColour(bg);

    // The widgets that cache the colour they are built on (the variant switch's scrolled button
    // row, its buttons, the labels) resolve theirs the way the dialog's own pass resolves them.
    wxGetApp().UpdateDarkUIWin(this);
    Refresh();
}

void Tab::set_publish_fields_enabled(bool enabled)
{
    m_publish_fields_enabled = enabled;
    for (const PageShp &page : m_pages)
        for (const ConfigOptionsGroupShp &group : page->m_optgroups) {
            if (enabled)
                group->enable();
            else
                group->disable();
            // A widget row (the ramming parameters' Set button) has no Field: grey it with the row.
            group->set_widget_options_enabled(enabled);
        }
}

Tab::PublishHandlingSnapshot::PublishHandlingSnapshot(Tab &tab)
    : m_tab(tab)
{
    // A sidebar edit needs no snapshot, and a derived override may already have opened one for this
    // event: only the guard that captures it drops it.
    if (m_tab.m_publish_host && m_tab.m_config != nullptr && !m_tab.m_publish_handling_before) {
        m_tab.m_publish_handling_before = *m_tab.m_config;
        m_owner = true;
    }
}

Tab::PublishHandlingSnapshot::~PublishHandlingSnapshot()
{
    if (m_owner)
        m_tab.m_publish_handling_before.reset();
}

void Tab::set_publish_field_enabled(const std::string &opt_id, bool enabled)
{
    // The tab's rules win: a checked publish row may enable a field, but never one a rule disabled
    // with a reason. The registry keeps the key the rule passed, which is the base key for an
    // indexed field ("retraction_length" for "retraction_length#0").
    if (enabled) {
        const std::string base = publish_base_key(opt_id);
        enabled = m_option_state_registry.disabled_reason(opt_id) == nullptr &&
                  m_option_state_registry.disabled_reason(base) == nullptr;
    }
    for (const PageShp &page : m_pages)
        for (const ConfigOptionsGroupShp &group : page->m_optgroups) {
            if (Field *field = group->get_field(opt_id))
                field->toggle(enabled);
            group->set_widget_option_enabled(opt_id, enabled);
        }
}

// Whether `opt_id`'s value differs between the tab's private preset and its saved baseline.
// `field_index` is the config element the built field edits (-1 when it has no per-column index).
// A scalar or an option edited as one list is compared whole; any other vector at that element,
// with an unindexed field editing element 0 as the sidebar's own convention does.
static bool publish_option_differs_at(const DynamicPrintConfig &current, const DynamicPrintConfig &saved,
                                      const std::string &opt_id, int field_index)
{
    const std::string base = publish_base_key(opt_id);
    const ConfigOption *cur = current.option(base);
    if (cur == nullptr)
        return false;
    const ConfigOption *ref = saved.option(base);
    if (ref == nullptr)
        // A key the baseline does not hold was added after it: that is a modification.
        return true;
    if (cur->type() != ref->type())
        return true; // a type change is a modification
    if (cur->is_scalar() || is_edited_as_whole_list(current.def(), base))
        return *cur != *ref;
    const auto *cur_vector = dynamic_cast<const ConfigOptionVectorBase *>(cur);
    const auto *ref_vector = dynamic_cast<const ConfigOptionVectorBase *>(ref);
    const size_t element = field_index > 0 ? size_t(field_index) : size_t(0);
    if (cur_vector == nullptr || ref_vector == nullptr ||
        element >= cur_vector->size() || element >= ref_vector->size())
        return *cur != *ref;
    // The baseline with just this element taken from the current preset differs from the baseline
    // exactly when the element itself was edited.
    std::unique_ptr<ConfigOption> probe(ref->clone());
    if (auto *probe_vector = dynamic_cast<ConfigOptionVectorBase *>(probe.get()))
        probe_vector->set_at(cur, element, element);
    return *probe != *ref;
}

bool Tab::publish_line_is_modified(const Line &line) const
{
    if (m_presets == nullptr || m_config == nullptr)
        return false;
    const DynamicPrintConfig &saved = m_presets->get_selected_preset().config;
    std::vector<std::string> dirty; // computed once, and only for a widget-only row
    bool dirty_computed = false;
    for (const Option &option : line.get_options()) {
        // decorate() writes the flag on the active page's field: that is the row's own signal.
        if (Field *field = get_field(option.opt_id); field != nullptr) {
            if (field->m_is_modified_value)
                return true;
            continue;
        }
        // A field built on another page carries no flag before that page is decorated, so compare
        // its value: whole for a one-list option, otherwise at the element the owning group's map
        // resolves (switch_excluder() re-targets that index on a variant switch and leaves the
        // field's "#N" id at its build-time value).
        const ConfigOptionsGroup *owner = nullptr;
        for (const PageShp &page : m_pages) {
            if (page == nullptr)
                continue;
            for (const ConfigOptionsGroupShp &group : page->m_optgroups)
                if (group != nullptr && group->get_field(option.opt_id) != nullptr) {
                    owner = group.get();
                    break;
                }
            if (owner != nullptr)
                break;
        }
        if (owner != nullptr) {
            const auto it = owner->opt_map().find(option.opt_id);
            const int  field_index = it != owner->opt_map().end() ? it->second.second : -1;
            if (publish_option_differs_at(*m_config, saved, option.opt_id, field_index))
                return true;
            continue;
        }
        // A widget-only row (filament_ramming_parameters) draws a button instead of a field, so there
        // is no flag to read; compare its key against the private preset's saved copy.
        if (!dirty_computed) {
            dirty = m_presets->current_dirty_options(true);
            dirty_computed = true;
        }
        for (const std::string &key : dirty)
            if (key == option.opt_id ||
                (key.size() > option.opt_id.size() &&
                 key.compare(0, option.opt_id.size(), option.opt_id) == 0 &&
                 key[option.opt_id.size()] == '#'))
                return true;
    }
    return false;
}

void Tab::set_publish_page_indicator(const wxString &page_title, bool on)
{
    if (!m_publish_host || m_tabctrl == nullptr)
        return;
    // The page tree holds one item per shown page, in page order (rebuild_page_tree), so walk the
    // same order rather than matching the translated label.
    int item = 0;
    for (const PageShp &page : m_pages) {
        if (!page->get_show())
            continue;
        if (page->title() == page_title) {
            if (item < int(m_tabctrl->GetCount()))
                m_tabctrl->SetItemIndicator(static_cast<unsigned int>(item), on);
            return;
        }
        ++item;
    }
}

int Tab::last_resolved_column() const
{
    // The last variant column switch_excluder() resolved, unchanged by a later unresolved switch.
    // Kept apart from the switch's client data, which other rules read as the extruder index.
    return m_last_resolved_column;
}

int Tab::switch_selection() const
{
    if (m_extruder_switch != nullptr)
        return m_extruder_switch->GetSelection();
    if (m_variant_combo != nullptr)
        return m_variant_combo->GetSelection();
    return -1;
}

bool Tab::is_prepare_sidebar() const
{
    return m_parent && m_parent->is_prepare_sidebar();
}

void Tab::apply_sidebar_style()
{
    if (!is_prepare_sidebar() || !m_tabctrl) return;
    using namespace DesignSystem;
    const bool dark = wxGetApp().dark_mode();
    const wxColour surface(color_hex(ColorRole::Surface, dark));
    SetBackgroundColour(surface);
    m_top_panel->SetBackgroundColour(surface);
    // These controls were created while the preset header still had its default
    // background. Keep their native bitmap backing surfaces in sync as well.
    for (auto* button : {m_btn_save_preset, m_btn_delete_preset, m_btn_search, m_undo_btn})
        button->SetBackgroundColour(surface);
    update_label_colours();
    // Tinting converts the icon to an image; reuse it until the theme or scale changes.
    if (!m_sidebar_undo_bitmap.IsOk() || m_sidebar_undo_dark != dark || m_sidebar_undo_em != m_em_unit) {
        const wxBitmap undo_source = create_scaled_bitmap("undo", this, m_bmp_value_revert.px_cnt());
        wxImage undo_image = undo_source.ConvertToImage();
        const wxColour undo_tint(color_hex(ColorRole::AccentInk, dark));
        undo_image.SetRGB(wxRect(0, 0, undo_image.GetWidth(), undo_image.GetHeight()),
                          undo_tint.Red(), undo_tint.Green(), undo_tint.Blue());
        m_sidebar_undo_bitmap = wxBitmap(undo_image);
        m_sidebar_undo_bitmap.SetScaleFactor(undo_source.GetScaleFactor());
        m_sidebar_undo_dark = dark;
        m_sidebar_undo_em = m_em_unit;
    }
    // Rescaling reloads the untinted icon, so assign the tinted one every time.
    m_bmp_value_revert.bmp() = m_sidebar_undo_bitmap;
    const wxBitmap& undo_icon = has_changes_to_reset() ? m_bmp_value_revert.bmp() : m_bmp_white_bullet.bmp();
    m_undo_btn->SetBitmap(undo_icon);
    m_undo_btn->SetBitmapCurrent(undo_icon);
    m_undo_btn->SetBitmapPressed(undo_icon);
    m_undo_btn->SetBitmapFocus(undo_icon);
    m_top_sizer->SetMinSize(-1, FromDIP(control_md));
    if (auto* row = m_main_sizer->GetItem(m_top_panel)) row->SetBorder(FromDIP(4));
    if (m_variant_sizer)
        if (auto* row = m_main_sizer->GetItem(m_variant_sizer)) row->SetBorder(FromDIP(4));
    if (m_presets_choice) {
        m_presets_choice->set_sidebar_style();
        // The rounded field fill does not cover the window's corner pixels.
        m_presets_choice->SetBackgroundColour(surface);
    }
    if (auto* summary = process_summary(this)) summary->apply_style();
    for (auto* button : {m_btn_save_preset, m_btn_delete_preset, m_btn_search}) {
        button->SetMinSize(FromDIP(wxSize(24, control_md)));
        button->SetMaxSize(FromDIP(wxSize(24, control_md)));
        button->SetBitmapMargins(0, 0);
    }
    m_search_input->SetFont(font(TypeStyle::Body));
    m_search_input->SetMinSize(wxSize(-1, FromDIP(control_md)));
    apply_sidebar_tree_style();
    apply_sidebar_variant_style();
    m_parent->apply_sidebar_style();
    Layout();
}

void Tab::apply_sidebar_tree_style()
{
    if (!is_prepare_sidebar() || !m_tabctrl) return;
    using namespace DesignSystem;
    const bool dark = wxGetApp().dark_mode();
    const wxColour surface(color_hex(ColorRole::Surface, dark));
    const wxColour ink(color_hex(ColorRole::Ink, dark));
    const wxColour muted(color_hex(ColorRole::InkMuted, dark));
    m_tabctrl->SetFont(font(TypeStyle::Label));
    m_tabctrl->SetBackgroundColour(surface);
    m_tabctrl->SetBackgroundColor(StateColor::resolved(surface));
    m_tabctrl->SetBorderColor(StateColor::resolved(wxColour(color_hex(ColorRole::Line, dark))));
    m_tabctrl->SetSidebarStyle(ColorRole::AccentInk);
    m_tabctrl->SetMinSize(wxSize(-1, FromDIP(row_height)));
    for (wxWindow* child : m_tabctrl->GetChildren()) {
        if (auto* button = dynamic_cast<Button*>(child)) {
            button->SetPaddingSize(FromDIP(wxSize(2, 6)));
            button->SetBackgroundColour(surface);
            button->SetBackgroundColor(StateColor());
            button->SetBorderColor(StateColor());
        }
    }
    unsigned int item = 0;
    for (const auto& page : m_pages) {
        if (!page->get_show()) continue;
        // Preserve the modified-category indicator and reset semantics.
        m_tabctrl->SetItemTextColour(item++, page->get_item_colour() == m_modified_label_clr ?
            StateColor(std::make_pair(page->get_item_colour(), static_cast<int>(StateColor::Normal))) :
            StateColor::resolved(StateColor(std::make_pair(muted, static_cast<int>(StateColor::NotChecked)), std::make_pair(ink, static_cast<int>(StateColor::Normal)))));
    }
    if (m_tabctrl->GetCount() > 0) m_tabctrl->Rescale();
}

void Tab::apply_sidebar_variant_style()
{
    if (!is_prepare_sidebar() || !m_extruder_switch) return;
    using namespace DesignSystem;
    const bool dark = wxGetApp().dark_mode();
    const wxColour surface(color_hex(ColorRole::Surface, dark));
    const wxColour ink(color_hex(ColorRole::Ink, dark));
    const wxColour muted(color_hex(ColorRole::InkMuted, dark));
    if (auto* left = m_variant_sizer->GetItem(std::size_t(0))->GetSizer())
        for (auto* item : left->GetChildren())
            if (auto* label = dynamic_cast<wxStaticText*>(item->GetWindow())) {
                label->SetFont(font(TypeStyle::Caption));
                label->SetForegroundColour(muted);
            }
    const wxColour field(color_hex(ColorRole::Field, dark));
    const wxColour hover(color_hex(ColorRole::SurfaceHover, dark));
    const StateColor segment_background = StateColor::resolved(StateColor(
        std::make_pair(hover, static_cast<int>(StateColor::Checked)),
        std::make_pair(surface, static_cast<int>(StateColor::Hovered)),
        std::make_pair(field, static_cast<int>(StateColor::Normal))));
    m_extruder_switch->SetFont(font(TypeStyle::Label));
    m_extruder_switch->SetButtonCornerRadius(FromDIP(radius_sm));
    m_extruder_switch->SetButtonPadding(wxSize(6, 4));
    m_extruder_switch->SetBackgroundColour(field);
    m_extruder_switch->StaticBox::SetBackgroundColor(StateColor::resolved(field));
    m_extruder_switch->SetBackgroundColor(segment_background);
    m_extruder_switch->SetTextColor(StateColor::resolved(StateColor(
        std::make_pair(wxColour(color_hex(ColorRole::InkDisabled, dark)), static_cast<int>(StateColor::Disabled)),
        std::make_pair(ink, static_cast<int>(StateColor::Checked)),
        std::make_pair(muted, static_cast<int>(StateColor::Hovered)),
        std::make_pair(muted, static_cast<int>(StateColor::Normal)))));
    for (wxWindow* child : m_extruder_switch->GetChildren())
        child->SetBackgroundColour(field);
    for (unsigned int i = 0; i < m_extruder_switch->GetCount(); ++i) {
        auto* button = m_extruder_switch->GetButton(i);
        button->SetFont(font(TypeStyle::Label));
        button->SetBackgroundColour(field);
        button->SetBackgroundColor(segment_background);
        button->SetMinSize(FromDIP(wxSize(60, control_md)));
        int toolhead;
        NozzleVolumeType volume;
        parse_extruder_selection(int(i), toolhead, volume);
        button->SetToolTip(format_wxstr(_L("Settings for %1% (%2%)"),
            m_extruder_switch->GetOptionText(i), _L(get_nozzle_volume_type_string(volume))));
    }
    m_extruder_switch->Rescale();
    update_extruder_switch_colors();
    if (m_extruder_sync_box) m_extruder_sync_box->SetBackgroundColour(surface);
}

DynamicPrintConfig Tab::inherited_process_values() const
{
    auto* plater = wxGetApp().plater();
    if (m_type != Preset::TYPE_PRINT || !is_prepare_sidebar() || !plater || !plater->get_partplate_list().independent_setups())
        return {};
    const auto& plates = plater->get_partplate_list();
    if (!plates.get_curr_plate()) return {};
    return plates.process().inherited(plates.get_curr_plate_index());
}

bool Tab::has_changes_to_reset() const
{
    if (!m_inherited_baseline) return m_presets->get_edited_preset().is_dirty;
    return std::any_of(m_options_list.begin(), m_options_list.end(),
                       [](const auto& option) { return (option.second & osInitValue) == 0; });
}

Tab* Tab::scope_editor() const
{
    return m_type == Preset::TYPE_PRINT && m_parent ? m_parent->scope_tab() : nullptr;
}

void Tab::parse_extruder_selection(int selection, int &extruder_id, NozzleVolumeType &nozzle_type)
{
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    int  extruder_nums  = m_preset_bundle->get_printer_extruder_count();

    int current_index = 0;

    for (int i = 0; i < extruder_nums; ++i) {
        NozzleVolumeType volume_type = NozzleVolumeType(nozzle_volumes->values[i]);

        if (volume_type == NozzleVolumeType::nvtHybrid) {
            if (selection == current_index) {
                extruder_id = i;
                nozzle_type = NozzleVolumeType::nvtStandard;
                return;
            } else if (selection == current_index + 1) {
                extruder_id = i;
                nozzle_type = NozzleVolumeType::nvtHighFlow;
                return;
            }
            current_index += 2;
        } else {
            if (selection == current_index) {
                extruder_id = i;
                nozzle_type = volume_type;
                return;
            }
            current_index += 1;
        }
    }

    extruder_id = 0;
    nozzle_type = NozzleVolumeType::nvtStandard;
}

int Tab::calculate_selection_index_for_extruder(int extruder_id, NozzleVolumeType nozzle_type)
{
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    int  extruder_nums  = m_preset_bundle->get_printer_extruder_count();

    int index = 0;

    for (int i = 0; i < extruder_nums; ++i) {
        if (i == extruder_id) {
            NozzleVolumeType volume_type = NozzleVolumeType(nozzle_volumes->values[i]);
            if (volume_type == NozzleVolumeType::nvtHybrid) {
                return nozzle_type == NozzleVolumeType::nvtHighFlow ? index + 1 : index;
            } else {
                return index;
            }
        }

        NozzleVolumeType volume_type = NozzleVolumeType(nozzle_volumes->values[i]);
        index += (volume_type == NozzleVolumeType::nvtHybrid) ? 2 : 1;
    }

    return 0;
}

int Tab::get_current_active_extruder()
{
    if (m_extruder_switch && m_extruder_switch->IsThisEnabled()) {
        int selection = m_extruder_switch->GetSelection();
        int extruder_id;
        NozzleVolumeType nozzle_type;
        parse_extruder_selection(selection, extruder_id, nozzle_type);
        return extruder_id;
    }
    return 0;
}

void Tab::add_scaled_button(wxWindow* parent,
                            ScalableButton** btn,
                            const std::string& icon_name,
                            const wxString& label/* = wxEmptyString*/,
                            long style /*= wxBU_EXACTFIT | wxNO_BORDER*/)
{
    *btn = new ScalableButton(parent, wxID_ANY, icon_name, label, wxDefaultSize, wxDefaultPosition, style, true);
    (*btn)->SetBackgroundColour(parent->GetBackgroundColour());
    m_scaled_buttons.push_back(*btn);
}

void Tab::add_scaled_bitmap(wxWindow* parent,
                            ScalableBitmap& bmp,
                            const std::string& icon_name)
{
    bmp = ScalableBitmap(parent, icon_name);
    m_scaled_bitmaps.push_back(&bmp);
}

void Tab::load_initial_data()
{
    m_config = &m_presets->get_edited_preset().config;
    bool has_parent = m_presets->get_selected_preset_parent() != nullptr;
    m_bmp_non_system = has_parent ? &m_bmp_value_unlock : &m_bmp_white_bullet;
    m_ttg_non_system = has_parent ? &m_ttg_value_unlock : &m_ttg_white_bullet_ns;
    m_tt_non_system  = has_parent ? &m_tt_value_unlock  : &m_ttg_white_bullet_ns;
}

Slic3r::GUI::PageShp Tab::add_options_page(const wxString& title, const std::string& icon, bool is_extruder_pages /*= false*/)
{
    // Index of icon in an icon list $self->{icons}.
    auto icon_idx = 0;
    if (!icon.empty()) {
        icon_idx = (m_icon_index.find(icon) == m_icon_index.end()) ? -1 : m_icon_index.at(icon);
        if (icon_idx == -1) {
            // Add a new icon to the icon list.
            m_scaled_icons_list.push_back(ScalableBitmap(this, icon, 32, false, true));
            //m_icons->Add(m_scaled_icons_list.back().bmp());
            icon_idx = ++m_icon_count;
            m_icon_index[icon] = icon_idx;
        }

        if (m_category_icon.find(title) == m_category_icon.end()) {
            // Add new category to the category_to_icon list.
            m_category_icon[title] = icon;
        }
    }
    // Initialize the page.
    //BBS: GUI refactor
    PageShp page = std::make_shared<Page>(m_page_view, title, icon_idx, this);
//	page->SetBackgroundStyle(wxBG_STYLE_SYSTEM);
#ifdef __WINDOWS__
//	page->SetDoubleBuffered(true);
#endif //__WINDOWS__

    if (dynamic_cast<TabPrint*>(this)) {
        page->m_split_multi_line = true;
        page->m_option_label_at_right = true;
    }

    if (!is_extruder_pages)
        m_pages.push_back(page);

    page->set_config(m_config);
    return page;
}

// Names of categories is save in English always. We translate them only for UI.
// But category "Extruder n" can't be translated regularly (using _()), so
// just for this category we should splite the title and translate "Extruder" word separately
wxString Tab::translate_category(const wxString& title, Preset::Type preset_type, bool translate)
{
    auto tr = [translate](const wxString& s) { return translate ? _(s) : s; };
    if (preset_type == Preset::TYPE_PRINTER && title.Contains("Extruder ")) {
        auto preset = wxGetApp().preset_bundle;
        if (preset && preset->is_bbl_vendor()) {
            if (title == "Extruder 1") return tr(L("Left Extruder"));
            if (title == "Extruder 2") return tr(L("Right Extruder"));
        }
        return tr(L("Extruder")) + title.SubString(8, title.Last());
    }
    // Orca: one "Extruder" page serves all extruders; name it "Extruders" when there are several.
    if (preset_type == Preset::TYPE_PRINTER && title == "Extruder") {
        auto preset = wxGetApp().preset_bundle;
        if (preset && preset->get_printer_extruder_count() > 1)
            return tr(L("Extruders"));
    }
    return tr(title);
}

void Tab::OnActivate()
{
    //BBS: GUI refactor
    //noUpdates seems not working
    //wxWindowUpdateLocker noUpdates(this);
/*#ifdef __WXOSX__
//    wxWindowUpdateLocker noUpdates(this);
    auto size = GetSizer()->GetSize();
    m_tmp_panel->GetSizer()->SetMinSize(size.x + m_size_move, size.y);
    Fit();
    m_size_move *= -1;
#endif // __WXOSX__*/

#ifdef __WXMSW__
    // Workaround for tooltips over Tree Controls displayed over excessively long
    // tree control items, stealing the window focus.
    //
    // In case the Tab was reparented from the MainFrame to the floating dialog,
    // the tooltip created by the Tree Control before reparenting is not reparented,
    // but it still points to the MainFrame. If the tooltip pops up, the MainFrame
    // is incorrectly focussed, stealing focus from the floating dialog.
    //
    // The workaround is to delete the tooltip control.
    // Vojtech tried to reparent the tooltip control, but it did not work,
    // and if the Tab was later reparented back to MainFrame, the tooltip was displayed
    // at an incorrect position, therefore it is safer to just discard the tooltip control
    // altogether.
    HWND hwnd_tt = TreeView_GetToolTips(m_tabctrl->GetHandle());
    if (hwnd_tt) {
	    HWND hwnd_toplevel 	= find_toplevel_parent(m_tabctrl)->GetHandle();
	    HWND hwnd_parent 	= ::GetParent(hwnd_tt);
	    if (hwnd_parent != hwnd_toplevel) {
	    	::DestroyWindow(hwnd_tt);
			TreeView_SetToolTips(m_tabctrl->GetHandle(), nullptr);
	    }
    }
#endif

    // The OnActivate() that shows the tab builds the page.
    if (!m_publish_host && wxGetApp().mainframe != nullptr && !wxGetApp().mainframe->is_active_and_shown_tab(m_parent))
        return;

    // BBS: select on first active
    if (!m_active_page)
        restore_last_select_item();

    //BBS: GUI refactor
    m_page_view->Freeze();

    // create controls on active page
    activate_selected_page([](){});
    //BBS: GUI refactor
    //m_main_sizer->Layout();
    m_parent->Layout();

#ifdef _MSW_DARK_MODE
    // Because of DarkMode we use our own Notebook (inherited from wxSiplebook) instead of wxNotebook
    // And it looks like first Layout of the page doesn't update a size of the m_presets_choice
    // So we have to set correct size explicitely
   /* if (wxSize ok_sz = wxSize(35 * m_em_unit, m_presets_choice->GetBestSize().y);
        ok_sz != m_presets_choice->GetSize()) {
        m_presets_choice->SetMinSize(ok_sz);
        m_presets_choice->SetSize(ok_sz);
        GetSizer()->GetItem(size_t(0))->GetSizer()->Layout();
        if (wxGetApp().tabs_as_menu())
            m_presets_choice->update();
    }*/
#endif // _MSW_DARK_MODE
    Refresh();

    //BBS: GUI refactor
    m_page_view->Thaw();
}

void Tab::update_label_colours()
{
    if (auto* scope = scope_editor()) scope->update_label_colours();
    m_default_text_clr = wxGetApp().get_label_clr_default();
    const wxColour modified = resolve_modified_label_colour(is_prepare_sidebar());
    if (m_sys_label_clr == wxGetApp().get_label_clr_sys() && m_modified_label_clr == modified)
        return;
    m_sys_label_clr = wxGetApp().get_label_clr_sys();
    m_modified_label_clr = modified;

    //update options "decoration"
    for (const auto& opt : m_options_list)
    {
        const wxColour *color = &m_sys_label_clr;

        // value isn't equal to system value
        if ((opt.second & osSystemValue) == 0) {
            // value is equal to last saved
            if ((opt.second & osInitValue) != 0)
                color = &m_default_text_clr;
            // value is modified
            else
                color = &m_modified_label_clr;
        }
        if (opt.first == "printable_area"            ||
            opt.first == "compatible_prints"    || opt.first == "compatible_printers"           ) {
            if (Line* line = get_line(opt.first))
                line->set_label_colour(color);
            continue;
        }

        Field* field = get_field(opt.first);
        if (field == nullptr) continue;
        field->set_label_colour(color);
    }

    auto cur_item = m_tabctrl->GetFirstVisibleItem();
    if (cur_item < 0 || !m_tabctrl->IsVisible(cur_item))
        return;
    while (cur_item >= 0) {
        auto title = m_tabctrl->GetItemText(cur_item);
        for (auto page : m_pages)
        {
            if (translate_category(page->title(), m_type) != title)
                continue;

            const wxColor *clr = !page->m_is_nonsys_values ? &m_sys_label_clr :
                page->m_is_modified_values ? &m_modified_label_clr :
                (m_type < Preset::TYPE_COUNT ? &m_default_text_clr : &m_modified_label_clr);

            m_tabctrl->SetItemTextColour(cur_item, clr == &m_modified_label_clr ? *clr : StateColor(
                        std::make_pair(0x6B6B6C, (int) StateColor::NotChecked),
                        std::make_pair(*clr, (int) StateColor::Normal)));
            break;
        }
        cur_item = m_tabctrl->GetNextVisible(cur_item);
    }

    decorate();
}

void Tab::decorate()
{
    if (m_inherited_baseline)
        m_tt_value_revert = format_wxstr(_L("Return to %1%."), wxGetApp().sidebar().settings_source_name());
    else if (dynamic_cast<TabPrintScope*>(this))
        m_tt_value_revert = wxGetApp().sidebar().settings_scope() == ProcessSettingsScope::Batch ?
            _L("Remove this pending change.") : _L("Return to the print preset value.");
    else
        m_tt_value_revert = _L("Click to drop current modifications and reset to saved value.");
    auto source_values = inherited_process_values();
    wxString source_name;
    std::vector<std::string> mixed_source;
    const bool scope_editor = dynamic_cast<TabPrintScope*>(this) != nullptr;
    const bool pending_batch = scope_editor && wxGetApp().sidebar().settings_scope() == ProcessSettingsScope::Batch;
    if (!source_values.empty()) source_name = wxGetApp().sidebar().settings_source_name();
    else if (scope_editor && wxGetApp().plater()->get_partplate_list().independent_setups()) {
        const auto view = wxGetApp().sidebar().settings_scope_view();
        source_values = view.inherited;
        mixed_source = view.mixed_inherited;
        const auto& setup = wxGetApp().plater()->get_partplate_list().get_curr_plate()->print_setup();
        source_name = setup.config.has("print_settings_id") ? from_u8(setup.config.opt_string("print_settings_id")) : _L("the embedded print preset");
    }
    for (const auto& opt : m_options_list)
    {
        Field*      field = nullptr;
        bool        option_without_field = false;

        if (opt.first == "printable_area" ||
            opt.first == "compatible_prints" || opt.first == "compatible_printers")
            option_without_field = true;

        if (!option_without_field) {
            field = get_field(opt.first);
            if (!field)
                continue;
        }

        bool is_nonsys_value = false;
        bool is_modified_value = true;
        const ScalableBitmap* sys_icon  = &m_bmp_value_lock;
        const ScalableBitmap* icon      = &m_bmp_value_revert;

        const wxColour* color = m_is_default_preset ? &m_default_text_clr : &m_sys_label_clr;

        const wxString* sys_tt  = &m_tt_value_lock;
        const wxString* tt      = &m_tt_value_revert;

        // value isn't equal to system value
        if ((opt.second & osSystemValue) == 0) {
            is_nonsys_value = true;
            sys_icon = m_bmp_non_system;
            sys_tt = m_tt_non_system;
            // value is equal to last saved
            if ((opt.second & osInitValue) != 0)
                color = &m_default_text_clr;
            // value is modified
            else
                color = &m_modified_label_clr;
        }
        if ((opt.second & osInitValue) != 0)
        {
            is_modified_value = false;
            icon = &m_bmp_white_bullet;
            tt = &m_tt_white_bullet;
        }

        if (opt.first == "compatible_prints" || opt.first == "compatible_printers") {
            bool sys_page      = true;
            bool modified_page = false;
            if (m_type == Slic3r::Preset::TYPE_PRINTER) {
                sys_page      = m_presets->get_selected_preset_parent() != nullptr;
                modified_page = false;
            } else {
                if (opt.first == "compatible_prints") {
                    get_sys_and_mod_flags("compatible_prints", sys_page, modified_page);
                    // Don't call for "compatible_printers"
                } else if (opt.first == "compatible_printers") {
                    get_sys_and_mod_flags("compatible_printers", sys_page, modified_page);
                    if (m_type == Slic3r::Preset::TYPE_FILAMENT || m_type == Slic3r::Preset::TYPE_SLA_MATERIAL) {
                        get_sys_and_mod_flags("compatible_prints", sys_page, modified_page);
                    }
                }
            }
            if (!sys_page) {
                is_nonsys_value = true;
                sys_icon        = m_bmp_non_system;
                sys_tt          = m_tt_non_system;

                if (!modified_page)
                    color = &m_default_text_clr;
                else
                    color = &m_modified_label_clr;
            }

            if (!modified_page) {
                is_modified_value = false;
                icon              = &m_bmp_white_bullet;
                tt                = &m_tt_white_bullet;
            }

        }

        if (option_without_field) {
            if (Line* line = get_line(opt.first)) {
                line->set_undo_bitmap(icon);
                line->set_undo_to_sys_bitmap(sys_icon);
                line->set_undo_tooltip(tt);
                line->set_undo_to_sys_tooltip(sys_tt);
                line->set_label_colour(color);
            }
            continue;
        }

        // Fields are pooled and reused across printers. Refresh their source
        // along with their value instead of retaining a previous plate's tooltip.
        if (const auto* value = source_values.option(opt.first)) {
            const auto* def = print_config_def.get(opt.first);
            if (def) {
                const bool mixed = std::find(mixed_source.begin(), mixed_source.end(), opt.first) != mixed_source.end();
                wxString shown = mixed ? _L("Different values on these plates") : from_u8(value->serialize());
                if (!mixed && value->type() == coBool) shown = value->getBool() ? _L("Enabled") : _L("Disabled");
                if (!mixed && !def->sidetext.empty() && !shown.EndsWith("%") && value->type() != coBool)
                    shown += " " + (def->sidetext == "mm or %" ? _L("mm") : _L(def->sidetext));
                wxString field_source = source_name;
                if (m_inherited_baseline) {
                    const auto& plates = wxGetApp().plater()->get_partplate_list();
                    const auto& setup = plates.get_curr_plate()->print_setup();
                    const auto source = plates.process().source_of(plates.get_curr_plate_index(), opt.first);
                    switch (source.layer) {
                    case ProcessValueSource::Layer::Shared: field_source = from_u8(source.name); break;
                    case ProcessValueSource::Layer::Stage: {
                        const auto named = std::find_if(plates.stages().begin(), plates.stages().end(), [&](const auto& item) { return item.id == source.name; });
                        field_source = named == plates.stages().end() ? _L("this stage's shared settings") : from_u8(named->name);
                        break;
                    }
                    case ProcessValueSource::Layer::Project: field_source = _L("this project's shared settings"); break;
                    case ProcessValueSource::Layer::Preset:
                        field_source = setup.config.has("print_settings_id") ? from_u8(setup.config.opt_string("print_settings_id")) : _L("the embedded print preset");
                    }
                }
                wxString tooltip = _L(def->tooltip) + "\n\n" + (pending_batch ?
                    format_wxstr(_L("Before this edit: %1%"), shown) : format_wxstr(_L("From %1%: %2%"), field_source, shown));
                if (value->type() != coBool && value->type() != coEnum && def->min > -FLT_MAX && def->max < FLT_MAX)
                    tooltip += "\n" + format_wxstr(_L("Range: %1% to %2%"), double_to_string(def->min), double_to_string(def->max));
                if (auto* window = field->getWindow()) {
                    window->SetToolTip(tooltip);
                    for (auto* child : window->GetChildren()) child->SetToolTip(tooltip);
                }
                if (auto* line = get_line(opt.first)) line->label_tooltip = tooltip;
            }
        }
        field->m_is_nonsys_value = is_nonsys_value;
        field->m_is_modified_value = is_modified_value;
        field->set_undo_bitmap(icon);
        //BBS: GUI refactor
        field->set_undo_to_sys_bitmap(sys_icon);
        field->set_undo_tooltip(tt);
        field->set_undo_to_sys_tooltip(sys_tt);
        field->set_label_colour(color);

        if (field->has_edit_ui())
            field->set_edit_bitmap(&m_bmp_edit_value);

    }

    if (m_active_page)
        m_active_page->refresh();
}

void Tab::filter_diff_option(std::vector<std::string> &options)
{
    for (auto &opt : options) {
        const auto hash_pos = opt.find_last_of('#');
        if (hash_pos == std::string::npos) continue;
        bool found = false;
        for (auto page : m_pages) {
            if (auto iter = page->m_opt_id_map.find(opt); iter != page->m_opt_id_map.end()) {
                opt = iter->second;
                found = true;
                break;
            }
        }
        if (!found) opt = opt.substr(0, hash_pos);
    }
    options.erase(std::remove(options.begin(), options.end(), ""), options.end());
}

// Update UI according to changes
void Tab::update_changed_ui()
{
    if (m_postpone_update_ui)
        return;

    const bool deep_compare = (m_type == Preset::TYPE_PRINTER || m_type == Preset::TYPE_PRINT || m_type == Preset::TYPE_FILAMENT
            || m_type == Preset::TYPE_SLA_MATERIAL || m_type == Preset::TYPE_MODEL);
    auto dirty_options = m_presets->current_dirty_options(deep_compare);
    auto nonsys_options = m_presets->current_different_from_parent_options(deep_compare);
    if (m_type == Preset::TYPE_PRINTER && static_cast<TabPrinter*>(this)->m_printer_technology == ptFFF) {
        TabPrinter* tab = static_cast<TabPrinter*>(this);
        if (tab->m_initial_extruders_count != tab->m_extruders_count)
            dirty_options.emplace_back("extruders_count");
        if (tab->m_sys_extruders_count != tab->m_extruders_count)
            nonsys_options.emplace_back("extruders_count");
    }

    update_custom_dirty(dirty_options, nonsys_options);
    update_all_extruder_options_status();

    filter_diff_option(dirty_options);
    filter_diff_option(nonsys_options);

    // On an independent plate, a process value is a change only where it differs
    // from what the plate inherits. Row reset returns to the same values.
    const auto inherited = inherited_process_values();
    m_inherited_baseline = !inherited.empty();
    if (m_inherited_baseline) {
        dirty_options.erase(std::remove_if(dirty_options.begin(), dirty_options.end(),
            [&inherited](const std::string& key) { return inherited.has(key); }), dirty_options.end());
        for (const auto& key : inherited.keys())
            if (const auto* value = m_config->option(key); value && *value != *inherited.option(key))
                dirty_options.push_back(key);
    }

    if (m_inherited_baseline) {
        // Explicit values stay changes even where they equal the source, except on a following plate.
        const auto& process = wxGetApp().plater()->get_partplate_list().get_curr_plate()->print_setup().process;
        if (process.source() != ProcessSource::Following) {
            const auto pins = process.overrides().keys();
            dirty_options.insert(dirty_options.end(), pins.begin(), pins.end());
        }
    }
    if (auto* summary = process_summary(this)) {
        const std::set<std::string> changes(dirty_options.begin(), dirty_options.end());
        summary->set_change_count(changes.size(), m_inherited_baseline);
    }

    for (auto& it : m_options_list)
        it.second = m_opt_status_value;

    for (auto opt_key : dirty_options) {
        auto iter = m_options_list.find(opt_key);
        if (iter != m_options_list.end())
            iter->second &= ~osInitValue;
    }
    for (auto opt_key : nonsys_options) {
        auto iter = m_options_list.find(opt_key);
        if (iter != m_options_list.end())
            iter->second &= ~osSystemValue;
    }

    decorate();
    update_extruder_switch_colors();

    // A publish tab is destroyed when the dialog replaces it, possibly before this update runs, so
    // the queued call must test the tab is still alive rather than trust the captured pointer.
    wxWeakRef<Tab> self(this);
    wxTheApp->CallAfter([self]() {
        if (self && self->parent()) //To avoid a crash, parent should be exist for a moment of a tree updating
            self->update_changed_tree_ui();
    });
    // BBS:
    update_undo_buttons();
}

template<class T>
void add_correct_opts_to_options_list(const std::string &opt_key, std::map<std::string, int>& map, Tab *tab, const int& value)
{
    map.emplace(opt_key + "#0", value);
}

std::string Tab::options_list_storage_key(const std::string& opt_key) const
{
    if (m_config == nullptr || !m_config->has(opt_key))
        return opt_key;

    const ConfigOption* option = m_config->option(opt_key);
    if (option == nullptr || !option->is_vector())
        return opt_key;

    return is_edited_as_whole_list(m_config->def(), opt_key) ? opt_key : opt_key + "#0";
}

// Orca: deep_diff() flags every vector entry at or past the reference vector's length as changed,
// whatever its value (e.g. the values of an extruder added by raising the extruder count). A vector
// grows by copying its first entry (ConfigOptionVector::resize), so such an entry only counts as
// changed when it differs from the reference's first entry, as before Orca's deep_diff() change.
// The change of the count itself shows on "extruders_count".
static void drop_unchanged_added_entries(std::vector<std::string> &options, const DynamicPrintConfig &current, const Preset *reference)
{
    if (reference == nullptr)
        return;
    // deep_diff() lists a key's entries one after another, so serialize each key's vectors once.
    std::string              serialized_key;
    std::vector<std::string> cur_values;
    std::string              ref_first;
    options.erase(std::remove_if(options.begin(), options.end(), [&](const std::string &opt) {
        const auto pos = opt.find('#');
        if (pos == std::string::npos)
            return false;
        const std::string key = opt.substr(0, pos);
        const size_t      idx = size_t(std::atoi(opt.c_str() + pos + 1));
        auto ref = dynamic_cast<const ConfigOptionVectorBase *>(reference->config.option(key));
        auto cur = dynamic_cast<const ConfigOptionVectorBase *>(current.option(key));
        if (ref == nullptr || cur == nullptr || idx < ref->size() || ref->size() == 0 || idx >= cur->size())
            return false;
        if (key != serialized_key) {
            serialized_key = key;
            cur_values     = cur->vserialize();
            ref_first      = ref->vserialize().front();
        }
        return cur_values[idx] == ref_first;
    }), options.end());
}

void Tab::update_all_extruder_options_status()
{
    if (!m_extruder_switch && !m_variant_combo) {
        return;
    }
    m_all_extruder_options_status.clear();

    int extruder_count = m_preset_bundle->get_printer_extruder_count();
    auto extruders = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnumsGeneric>("extruder_type");
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");

    if (!extruders || !nozzle_volumes || extruders->values.size() < size_t(extruder_count) ||
        nozzle_volumes->values.size() < size_t(extruder_count))
        return;

    std::set<int> all_config_indices;
    for (int extruder_id = 0; extruder_id < extruder_count; ++extruder_id) {
        for (auto nozzle_type : get_valid_nozzle_volume_type()) {
            auto variant_keys = extruder_variant_keys[m_type >= Preset::TYPE_COUNT ? Preset::TYPE_PRINT : m_type];
            int config_index = m_config->get_index_for_extruder(
                extruder_id + 1,
                variant_keys.first,
                ExtruderType(extruders->values[extruder_id]),
                nozzle_type,
                variant_keys.second
            );
            if (config_index >= 0) {
                all_config_indices.insert(config_index);
            }
        }
    }

    auto dirty_options = m_presets->current_dirty_options(true);
    auto nonsys_options = m_presets->current_different_from_parent_options(true);
    if (m_type == Preset::TYPE_PRINTER)
        update_custom_dirty(dirty_options, nonsys_options);
    auto filter_extruder_options = [](const std::vector<std::string>& options) {
        std::vector<std::string> filtered_options;
        for (const auto& opt : options) {
            if (opt.find('#') != std::string::npos) {
                filtered_options.push_back(opt);
            }
        }
        return filtered_options;
    };

    auto filtered_dirty_options = filter_extruder_options(dirty_options);
    auto filtered_nonsys_options = filter_extruder_options(nonsys_options);

    for (int config_index : all_config_indices) {
        int status_value = m_opt_status_value;
        for (const auto &opt_key : filtered_dirty_options) {
              m_all_extruder_options_status[opt_key] = status_value & ~osInitValue;
        }
        for (const auto &opt_key : filtered_nonsys_options) {
            auto iter = m_all_extruder_options_status.find(opt_key);
            if (iter != m_all_extruder_options_status.end()) {
                iter->second &= ~osSystemValue;
            } else {
                m_all_extruder_options_status[opt_key] = status_value & ~osSystemValue;
            }
        }
    }
}

void Tab::update_extruder_switch_colors()
{
    if (!m_extruder_switch && !m_variant_combo) {
        return;
    }

    auto options = generate_extruder_options();

    std::vector<PageShp> pages_to_check;
    if (m_active_page) {
        const wxString t = m_active_page->title();
        if (t == "Speed" || t == "Motion ability" || t == "Filament" ||
            t == "Setting Overrides" || t == "Multimaterial" || is_printer_extruder_page(m_active_page)) {
            for (auto &p : m_pages){
                if (p.get() == m_active_page) {
                    pages_to_check.push_back(p);
                    break;
                }
            }
        }
    }

    std::vector<unsigned int> modified_segments;
    for (size_t switch_index = 0; switch_index < options.size(); ++switch_index) {
        bool sys_extruder = true;
        bool modified_extruder = false;
        if (!pages_to_check.empty())
            check_extruder_options_status((int) switch_index, sys_extruder, modified_extruder, pages_to_check);
        // no matching page: clear the flag so the tag doesn't keep a stale color

        if (m_extruder_switch) {
            m_extruder_switch->SetModified(switch_index, modified_extruder);
            if (is_prepare_sidebar() && modified_extruder)
                modified_segments.push_back(static_cast<unsigned int>(switch_index));
        }
        if (m_variant_combo)   m_variant_combo->SetModified(switch_index, modified_extruder);
    }
    // SetModified restyles the whole switch, so apply the compact palette after
    // every flag has been updated rather than losing earlier labels in the loop.
    for (unsigned int index : modified_segments)
        m_extruder_switch->SetButtonTextColor(index, StateColor::resolved(
            wxColour(DesignSystem::color_hex(DesignSystem::ColorRole::AccentInk, wxGetApp().dark_mode()))));
}

void Tab::check_extruder_options_status(int index, bool &sys_extruder, bool &modified_extruder, const std::vector<PageShp>& pages_to_check)
{
    int config_index = index;
    int extruder_id  = index;
    if (m_type == Preset::TYPE_PRINT || m_type == Preset::TYPE_PRINTER || m_type == Preset::TYPE_MODEL) {
        NozzleVolumeType nozzle_type;
        parse_extruder_selection(index, extruder_id, nozzle_type);

        auto extruders = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnumsGeneric>("extruder_type");
        auto variant_keys = extruder_variant_keys[m_type >= Preset::TYPE_COUNT ? Preset::TYPE_PRINT : m_type];
        config_index = m_config->get_index_for_extruder(
            extruder_id + 1,
            variant_keys.first,
            ExtruderType(extruders->values[extruder_id]),
            nozzle_type,
            variant_keys.second
        );
    }

    for (auto page : pages_to_check) {
        /*if (page->title() != "Speed" && page->title() != "Motion ability" && page->title() != "Filament" && page->title() != "Setting Overrides" && page->title() != "Multimaterial") {
            continue;
        }*/
        for (auto group : page->m_optgroups) {
            for (const auto &kvp : group->opt_map()) {
                std::string base_opt_key = kvp.second.first;
                // For filament tab, common options will not change color when edited
                if (m_type == Preset::TYPE_FILAMENT && kvp.second.second == -1) {
                    continue;
                }

                unsigned int stride = 1;
                if (printer_options_with_variant_2.count(base_opt_key) > 0) {
                    stride = 2;
                }

                std::string target_opt_key = base_opt_key + "#" + std::to_string(config_index * stride);
                // Orca: on the printer's Extruder page only per-variant options use the variant column,
                // the others (nozzle_diameter, extruder_offset, ...) are indexed by the extruder.
                if (is_printer_extruder_page(page.get()) && printer_options_with_variant_1.count(base_opt_key) == 0)
                    target_opt_key = base_opt_key + "#" + std::to_string(extruder_id);

                auto status_iter = m_all_extruder_options_status.find(target_opt_key);
                if (status_iter != m_all_extruder_options_status.end()) {
                    bool found_modified_for_this_config = false;
                    const bool deep_compare = (m_type == Preset::TYPE_PRINTER || m_type == Preset::TYPE_PRINT || m_type == Preset::TYPE_FILAMENT || m_type == Preset::TYPE_SLA_MATERIAL ||
                                   m_type == Preset::TYPE_MODEL);
                    auto original_dirty_options = m_presets->current_dirty_options(deep_compare);
                    for (const std::string &orig_opt : original_dirty_options) {
                        if (orig_opt == target_opt_key) {
                            found_modified_for_this_config = true;
                            break;
                        }
                    }

                    if (found_modified_for_this_config) {
                        sys_extruder = (status_iter->second & osSystemValue) != 0;
                        modified_extruder |= (status_iter->second & osInitValue) == 0;

                        if (!sys_extruder && modified_extruder) { return; }
                    }
                }
            }
        }
    }
}

void Tab::init_options_list()
{
    if (!m_options_list.empty())
        m_options_list.clear();

    for (const std::string& opt_key : m_config->keys())
        m_options_list.emplace(options_list_storage_key(opt_key), m_opt_status_value);
}

void TabPrinter::init_options_list()
{
    Tab::init_options_list();
    if (m_printer_technology == ptFFF)
        m_options_list.emplace("extruders_count", m_opt_status_value);
}

void TabPrinter::msw_rescale()
{
    Tab::msw_rescale();

    if (m_reset_to_filament_color)
        m_reset_to_filament_color->msw_rescale();

    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();
}

void TabFilament::init_options_list()
{
    if (!m_options_list.empty())
        m_options_list.clear();

    for (const std::string &opt_key : m_config->keys()) {
        if (filament_options_with_variant.find(opt_key) == filament_options_with_variant.end())
            m_options_list.emplace(opt_key, m_opt_status_value);
        else
            m_options_list.emplace(opt_key + "#0", m_opt_status_value);
    }
}

void Tab::get_sys_and_mod_flags(const std::string& opt_key, bool& sys_page, bool& modified_page)
{
    auto opt = m_options_list.find(opt_key);
    if (opt == m_options_list.end())
        return;
    // If the value is empty, clear the system flag
    if (opt_key == "compatible_printers" || opt_key == "compatible_prints") {
        auto* compatible_values = m_config->option<ConfigOptionStrings>(opt_key);
        if (compatible_values && compatible_values->values.empty()) {
            sys_page = false; // Empty value should NOT be treated as a system value
        }
    } else if (sys_page) {
        sys_page = (opt->second & osSystemValue) != 0;
    }

    modified_page |= (opt->second & osInitValue) == 0;

    //if (sys_page) sys_page = (opt->second & osSystemValue) != 0;
    //modified_page |= (opt->second & osInitValue) == 0;
}

void Tab::update_changed_tree_ui()
{
    if (m_options_list.empty()) {
        if (m_type == Preset::Type::TYPE_PLATE) {
            for (auto page : m_pages) {
                page->m_is_nonsys_values = false;
            }
        }
        return;
    }
    auto cur_item = m_tabctrl->GetFirstVisibleItem();
    if (cur_item < 0 || !m_tabctrl->IsVisible(cur_item))
        return;

    auto selected_item = m_tabctrl->GetSelection();
    auto selection = selected_item >= 0 ? m_tabctrl->GetItemText(selected_item) : "";

    while (cur_item >= 0) {
        auto title = m_tabctrl->GetItemText(cur_item);
        for (auto page : m_pages)
        {
            if (translate_category(page->title(), m_type) != title)
                continue;
            bool sys_page = true;
            bool modified_page = false;
            if (page->title() == "General") {
                std::initializer_list<const char*> optional_keys{ "extruders_count", "printable_area" };
                for (auto &opt_key : optional_keys) {
                    get_sys_and_mod_flags(opt_key, sys_page, modified_page);
                }
            }
            if (page->title() == "Dependencies") {
                if (m_type == Slic3r::Preset::TYPE_PRINTER) {
                    sys_page = m_presets->get_selected_preset_parent() != nullptr;
                    modified_page = false;
                } else {
                    if (m_type == Slic3r::Preset::TYPE_FILAMENT || m_type == Slic3r::Preset::TYPE_SLA_MATERIAL)
                        get_sys_and_mod_flags("compatible_prints", sys_page, modified_page);
                    get_sys_and_mod_flags("compatible_printers", sys_page, modified_page);
                }
            }
            if (page->title() == "Speed" || page->title() == "Motion ability" || page->title() == "Filament" || page->title() == "Setting Overrides" || page->title() == "Multimaterial" || is_printer_extruder_page(page.get())) {
                auto options = generate_extruder_options();
                for (size_t switch_index = 0; switch_index < options.size(); ++switch_index) {
                    std::vector<PageShp> pages_to_check = { page };
                    check_extruder_options_status(switch_index, sys_page, modified_page, pages_to_check);
                }
            }
            for (auto group : page->m_optgroups)
            {
                if (!sys_page && modified_page)
                    break;
                for (const auto &kvp : group->opt_map()) {
                    const std::string &opt_key = kvp.first;
                    get_sys_and_mod_flags(opt_key, sys_page, modified_page);
                }
            }

            const wxColor *clr = sys_page ? (m_is_default_preset ? &m_default_text_clr : &m_sys_label_clr) :
                                 (modified_page || m_type >= Preset::TYPE_COUNT) ? &m_modified_label_clr : &m_default_text_clr;

            if (page->set_item_colour(clr))
                m_tabctrl->SetItemTextColour(cur_item, clr == &m_modified_label_clr ? *clr : StateColor(
                        std::make_pair(0x6B6B6C, (int) StateColor::NotChecked),
                        std::make_pair(*clr, (int) StateColor::Normal)));

            page->m_is_nonsys_values = !sys_page;
            page->m_is_modified_values = modified_page;

            if (selection == title) {
                m_is_nonsys_values = page->m_is_nonsys_values;
                m_is_modified_values = page->m_is_modified_values;
            }
            break;
        }
        auto next_item = m_tabctrl->GetNextVisible(cur_item);
        cur_item = next_item;
    }
}

void Tab::update_undo_buttons()
{
    // A publish tab has no undo button.
    if (m_undo_btn == nullptr)
        return;
    // BBS: restore all pages in preset
    const bool resettable = has_changes_to_reset();
    const ScalableBitmap& undo_bitmap = resettable ? m_bmp_value_revert : m_bmp_white_bullet;
    m_undo_btn->SetBitmap_(undo_bitmap);
    if (is_prepare_sidebar()) {
        m_undo_btn->SetBitmapCurrent(undo_bitmap.bmp());
        m_undo_btn->SetBitmapPressed(undo_bitmap.bmp());
        m_undo_btn->SetBitmapFocus(undo_bitmap.bmp());
    }
    //m_undo_to_sys_btn-> SetBitmap_(m_is_nonsys_values   ? *m_bmp_non_system : m_bmp_value_lock);

    m_undo_btn->SetToolTip(!resettable ? m_ttg_white_bullet : m_inherited_baseline ?
        format_wxstr(_L("Return this plate’s changed print settings to %1%."), wxGetApp().sidebar().settings_source_name()) :
        _L("Click to reset all settings to the last saved preset."));
    //m_undo_to_sys_btn->SetToolTip(m_is_nonsys_values ? *m_ttg_non_system : m_ttg_value_lock);
}

void Tab::on_roll_back_value(const bool to_sys /*= true*/)
{
    // BBS: restore all pages in preset
    // if (!m_active_page) return;

    int os;
    if (to_sys)	{
        if (!m_is_nonsys_values) return;
        os = osSystemValue;
    }
    else {
        // BBS: restore all pages in preset
        if (!has_changes_to_reset()) return;
        os = osInitValue;
    }

    // An independent plate returns to the values it inherits from its preset and
    // the settings it follows. Check them before any field changes.
    const auto inherited = to_sys ? DynamicPrintConfig{} : inherited_process_values();
    ProcessSettingsEdit reset;
    if (!inherited.empty()) {
        const auto& plates = wxGetApp().plater()->get_partplate_list();
        reset = plates.process().prepare_reset(plates.get_curr_plate_index());
        if (!wxGetApp().sidebar().check_process_edit(reset)) return;
    }

    m_postpone_update_ui = true;

    // BBS: restore all preset
    for (auto page : m_pages)
    for (auto group : page->m_optgroups) {
        if (group->title == "Capabilities") {
            if ((m_options_list["extruders_count"] & os) == 0)
                to_sys ? group->back_to_sys_value("extruders_count") : group->back_to_initial_value("extruders_count");
        }
        if (group->title == "Size and coordinates") {
            if ((m_options_list["printable_area"] & os) == 0) {
                to_sys ? group->back_to_sys_value("printable_area") : group->back_to_initial_value("printable_area");
                load_key_value("printable_area", true/*some value*/, true);
            }
        }
        if (group->title == "Profile dependencies") {
            if (m_type != Preset::TYPE_PRINTER && (m_options_list["compatible_printers"] & os) == 0) {
                to_sys ? group->back_to_sys_value("compatible_printers") : group->back_to_initial_value("compatible_printers");
                load_key_value("compatible_printers", true/*some value*/, true);
            }
            if ((m_type == Preset::TYPE_FILAMENT || m_type == Preset::TYPE_SLA_MATERIAL) && (m_options_list["compatible_prints"] & os) == 0) {
                to_sys ? group->back_to_sys_value("compatible_prints") : group->back_to_initial_value("compatible_prints");
                load_key_value("compatible_prints", true/*some value*/, true);
            }
        }
        for (const auto &kvp : group->opt_map()) {
            const std::string &opt_key = kvp.first;
            auto iter = m_options_list.find(opt_key);
            if (iter != m_options_list.end() && (iter->second & os) == 0)
                to_sys ? group->back_to_sys_value(opt_key) : group->back_to_initial_value(opt_key);
        }
    }

    // BBS: restore all pages in preset
    if (!inherited.empty()) {
        m_config->apply(m_presets->get_selected_preset().config);
        m_config->apply(inherited);
        wxGetApp().plater()->get_partplate_list().process().apply(std::move(reset));
    } else
        m_presets->discard_current_changes();

    m_postpone_update_ui = false;

    // Orca: the restored config may have another extruder count than the tab shows.
    if (auto printer_tab = dynamic_cast<TabPrinter *>(this))
        printer_tab->sync_extruders_count();

    // When all values are rolled, then we have to update whole tab in respect to the reverted values
    update();
    if (m_active_page)
        m_active_page->update_visibility(m_mode, true);

    // BBS: restore all pages in preset, update_dirty also update combobox
    update_dirty();

    if (m_compatible_printers.checkbox) {
        bool is_empty = m_config->option<ConfigOptionStrings>("compatible_printers")->values.empty();
        m_compatible_printers.checkbox->SetValue(is_empty);
        is_empty ? m_compatible_printers.btn->Disable() : m_compatible_printers.btn->Enable();
    }
    if (m_compatible_prints.checkbox) {
        bool is_empty = m_config->option<ConfigOptionStrings>("compatible_prints")->values.empty();
        m_compatible_prints.checkbox->SetValue(is_empty);
        is_empty ? m_compatible_prints.btn->Disable() : m_compatible_prints.btn->Enable();
    }

    m_page_view->GetParent()->Layout();
}

// Update the combo box label of the selected preset based on its "dirty" state,
// comparing the selected preset config with $self->{config}.
void Tab::update_dirty()
{
    if (m_postpone_update_ui)
        return;

    if (m_presets_choice) {
        m_presets_choice->update_dirty();
        // A print value edit only changes the preset's dirty label, updated above.
        // Rebuilding the selectors also restyles the unrelated printer controls.
        on_presets_changed(m_type != Preset::TYPE_PRINT);
    } else {
        m_presets->update_dirty();
    }
    update_changed_ui();
}

void Tab::update_tab_ui(bool update_plater_presets)
{
    if (m_presets_choice) {
        m_presets_choice->update();
        if (update_plater_presets)
            on_presets_changed();
    }
}

// Load a provied DynamicConfig into the tab, modifying the active preset.
// This could be used for example by setting a Wipe Tower position by interactive manipulation in the 3D view.
void Tab::load_config(const DynamicPrintConfig& config)
{
    bool modified = 0;
    for(auto opt_key : m_config->diff(config)) {
        m_config->set_key_value(opt_key, config.option(opt_key)->clone());
        modified = 1;
    }
    if (modified) {
        update_dirty();
        //# Initialize UI components with the config values.
        reload_config();
        update();
    }
}

// The option keys a preset of `type` may hold. The tab's config shares the global
// print_config_def with every other preset type, so membership has to be checked against the
// preset type's own key list instead of the config definition, or a printer setting could be
// written into the process preset.
static const std::vector<std::string>& preset_type_options(Preset::Type type)
{
    static const std::vector<std::string> none;
    switch (type) {
    case Preset::TYPE_PRINT:    return Preset::print_options();
    case Preset::TYPE_FILAMENT: return Preset::filament_options();
    case Preset::TYPE_PRINTER:  return Preset::printer_options();
    default:                    return none;
    }
}

static const char* preset_type_name(Preset::Type type)
{
    switch (type) {
    case Preset::TYPE_PRINT:    return "process";
    case Preset::TYPE_FILAMENT: return "filament";
    case Preset::TYPE_PRINTER:  return "printer";
    default:                    return "preset";
    }
}

// Commit one option whose new value already sits in m_config through the same path a hand edit
// runs. The key-specific behaviour (ConfigOptionsGroup::on_change_OG, including the printer_agent
// canonicalization, the group's pre-checks and Tab::on_value_change()) runs exactly as for a hand
// edit. A built field supplies the field's typed/clamped value; otherwise the owning
// ConfigOptionsGroup builds the value from the config it edits and dispatches the same
// on_change_OG(). The option's page is reloaded from the config just committed first, so a built
// field reports the committed value rather than a stale one. No tab-wide refresh happens here: the
// caller does it once for the whole batch.
bool Tab::commit_preset_config_value(const std::string& opt_key)
{
    if (Page* field_page = nullptr; Field* field = get_field(opt_key, &field_page)) {
        field_page->reload_config();
        field->field_changed();
        return true;
    }
    for (const PageShp& page : m_pages)
        for (const ConfigOptionsGroupShp& group : page->m_optgroups)
            if (group->commit_config_value(opt_key))
                return true;
    return false;
}

// Set one option of the currently edited preset from its serialized string form, then run the
// same update path a hand edit runs. The edited preset is not saved: it only becomes dirty,
// exactly as if the field had been edited by hand.
void Tab::apply_preset_config_value(const std::string& opt_key, const std::string& value)
{
    apply_preset_config_values({{opt_key, value}});
}

// Apply a batch of settings as one transaction: parse and validate the whole batch first, then
// commit it through the same per-setting path apply_preset_config_value() uses, restoring the edited
// preset and the state derived from it if a setting fails. See the header for the contract and its
// limits.
void Tab::apply_preset_config_values(const std::vector<std::pair<std::string, std::string>>& values)
{
    if (m_config == nullptr)
        throw std::runtime_error("The preset configuration is not available");
    if (wxGetApp().plater() == nullptr)
        throw std::runtime_error("OrcaSlicer main window is not available");

    if (values.empty())
        return;

    const std::vector<std::string>& options = preset_type_options(m_type);

    // Preparation: reject every batch that cannot be applied before touching the edited preset, so a
    // bad key or value fails without a partial write. The key must belong to this preset type, it must
    // not repeat, and each value is strict-parsed into a scratch copy (the strict deserializer can
    // already have mutated an option when it rejects a bad value, so the check has to run somewhere
    // the edited preset is not affected). Callback failures cannot be prepared this way: a setting's
    // on_change callback is a GUI method, not a pure function of the config, so whether it throws is
    // only known by running it. That residual case is handled by the rollback below.
    std::set<std::string>   seen;
    DynamicPrintConfig      scratch(*m_config);
    for (const auto& kv : values) {
        const std::string& opt_key = kv.first;
        if (std::find(options.begin(), options.end(), opt_key) == options.end())
            throw std::invalid_argument(format("Unknown %1% preset setting \"%2%\"", preset_type_name(m_type), opt_key));
        if (!seen.insert(opt_key).second)
            throw std::invalid_argument(format("%1% preset setting \"%2%\" is set more than once in the same update",
                                               preset_type_name(m_type), opt_key));
        try {
            scratch.set_deserialize_strict(opt_key, kv.second);
        } catch (const ConfigurationError& err) {
            throw std::invalid_argument(err.what());
        }
    }

    // Rollback boundary: snapshot the whole edited config, not just the keys the batch names, because a
    // key-specific callback can adjust related settings of the edited preset (mutually exclusive
    // options, compatibility, and so on). A failure restores this config and then recomputes the state
    // derived from it.
    DynamicPrintConfig before(*m_config);
    try {
        for (const auto& kv : values) {
            m_config->set_deserialize_strict(kv.first, kv.second);
            if (!commit_preset_config_value(kv.first))
                // The GUI edits this setting through a custom widget rather than a group (e.g.
                // compatible_printers), so take the same shared no-field commit path the widget uses.
                // The value was written above, so saved mode skips the write and keeps the path's
                // compatibility recompute, dirty flag, preset-combo and plater updates.
                load_key_value(kv.first, boost::any(), /*saved_value=*/true);
        }
    } catch (...) {
        *m_config = before;
        // A callback can rewrite state derived from the config (compatibility marks, the preset
        // selector, dependent tabs, the Plater and, on the printer tab, the printer agent) before it
        // throws. Recompute that derived state from the restored config so none of it is left
        // reflecting the failed batch. Effects that are not a function of the config (a dialog the
        // user already accepted, an undo snapshot, a command already sent to a device, the target
        // selection) cannot be reversed here; see the header.
        m_preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
        reload_config();
        update_dirty();
        update();
        throw;
    }

    // Apply the batch's final state once. The commit paths above already maintained the dirty flag,
    // preset combo and, on the printer tab, the printer-agent switch; this reloads the visible page
    // and pushes the config to the Plater.
    reload_config();
    update_dirty();
    update();
}

// Reload current $self->{config} (aka $self->{presets}->edited_preset->config) into the UI fields.
void Tab::reload_config()
{
    if (m_active_page)
        m_active_page->reload_config();
    if (m_type == Preset::TYPE_PRINT && m_config != nullptr)
        m_last_sparse_infill_rotate_template_value = m_config->opt_string("sparse_infill_rotate_template");
}

void Tab::update_mode()
{
    if (auto* scope = scope_editor()) scope->update_mode();
    m_mode = m_publish_host ? comDevelop : wxGetApp().get_mode();
    if (auto* summary = process_summary(this)) summary->sync_mode();

    // toggle_options reads m_mode to gate Lines whose contents are mode-mixed
    // (e.g., a multi-option row where some options are Advanced and some Expert):
    // when all of a Line's options would be hidden, we hide the Line itself.
    // Without refreshing here, the toggle_visible state stays stale across mode
    // switches and Lines stay hidden.
    toggle_options();

    update_visibility();

    update_changed_tree_ui();
}

void Tab::notify_rules_applied()
{
    if (m_publish_host && m_on_rules_applied)
        m_on_rules_applied();
}

void Tab::update_visibility()
{
    Freeze(); // There is needed Freeze/Thaw to avoid a flashing after Show/Layout

    for (auto page : m_pages)
        page->update_visibility(m_mode, page.get() == m_active_page);
    rebuild_page_tree();

    // The Tab rewrote its lines' visibility; a hosted dialog re-applies its own filter on top.
    notify_rules_applied();

    if (m_type == Preset::TYPE_SLA_PRINT)
        update_description_lines();

    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();
    Thaw();
}

void Tab::msw_rescale()
{
    m_em_unit = em_unit(m_parent);

    if (m_top_sizer)
        m_top_sizer->SetMinSize(-1, 3 * m_em_unit);

    //BBS: GUI refactor
    //if (m_mode_sizer)
    //    m_mode_sizer->msw_rescale();
    if (m_presets_choice)
        m_presets_choice->msw_rescale();

    m_tabctrl->SetMinSize(wxSize(20 * m_em_unit, -1));

    // rescale buttons and cached bitmaps
    for (const auto btn : m_scaled_buttons)
        btn->msw_rescale();
    for (const auto bmp : m_scaled_bitmaps)
        bmp->msw_rescale();

    if (m_mode_view)
        m_mode_view->Rescale();
    if (m_extruder_switch)
        m_extruder_switch->Rescale();
    if (m_variant_combo)
        m_variant_combo->Rescale();

    if (m_detach_preset_btn)
        m_detach_preset_btn->msw_rescale();

    // rescale icons for tree_ctrl
    for (ScalableBitmap& bmp : m_scaled_icons_list)
        bmp.msw_rescale();
    // recreate and set new ImageList for tree_ctrl
    m_icons->RemoveAll();
    m_icons = new wxImageList(m_scaled_icons_list.front().bmp().GetWidth(), m_scaled_icons_list.front().bmp().GetHeight(), false);
    for (ScalableBitmap& bmp : m_scaled_icons_list)
        //m_icons->Add(bmp.bmp());
    m_tabctrl->AssignImageList(m_icons);

    // rescale options_groups
    if (m_active_page)
        m_active_page->msw_rescale();

    m_tabctrl->Rescale();

    //BBS: GUI refactor
    //Layout();
    apply_sidebar_style();
    m_parent->Layout();
}

void Tab::sys_color_changed()
{
    if (auto* scope = scope_editor()) scope->sys_color_changed();
    if (m_presets_choice)
        m_presets_choice->sys_color_changed();

    // update buttons and cached bitmaps
    for (const auto btn : m_scaled_buttons)
        btn->msw_rescale();
    for (const auto bmp : m_scaled_bitmaps)
        bmp->msw_rescale();
    if (m_detach_preset_btn)
        m_detach_preset_btn->msw_rescale();

    // update icons for tree_ctrl
    for (ScalableBitmap& bmp : m_scaled_icons_list)
        bmp.msw_rescale();
    // recreate and set new ImageList for tree_ctrl
    m_icons->RemoveAll();
    m_icons = new wxImageList(m_scaled_icons_list.front().bmp().GetWidth(), m_scaled_icons_list.front().bmp().GetHeight(), false);
    for (ScalableBitmap& bmp : m_scaled_icons_list)
        //m_icons->Add(bmp.bmp());
    m_tabctrl->AssignImageList(m_icons);

    // Colors for ui "decoration"
    update_label_colours();
#ifdef _WIN32
    wxWindowUpdateLocker noUpdates(this);
    //BBS: GUI refactor
    //if (m_mode_sizer)
    //    m_mode_sizer->msw_rescale();
    wxGetApp().UpdateDarkUI(this);
    wxGetApp().UpdateDarkUI(m_tabctrl);
#endif
    update_changed_tree_ui();

    // update options_groups
    if (m_active_page)
        m_active_page->sys_color_changed();
    if (m_extruder_switch)
        m_extruder_switch->Rescale();
    if (m_variant_combo)
        m_variant_combo->Rescale();

    //BBS: GUI refactor
    //Layout();
    apply_sidebar_style();
    m_parent->Layout();
}

Field* Tab::get_field(const t_config_option_key& opt_key, int opt_index/* = -1*/) const
{
    return m_active_page ? m_active_page->get_field(opt_key, opt_index) : nullptr;
}

Line* Tab::get_line(const t_config_option_key& opt_key)
{
    return m_active_page ? m_active_page->get_line(opt_key) : nullptr;
}

std::pair<OG_CustomCtrl*, bool*> Tab::get_custom_ctrl_with_blinking_ptr(const t_config_option_key& opt_key, int opt_index/* = -1*/)
{
    if (!m_active_page)
        return {nullptr, nullptr};

    std::pair<OG_CustomCtrl*, bool*> ret = {nullptr, nullptr};

    for (auto opt_group : m_active_page->m_optgroups) {
        ret = opt_group->get_custom_ctrl_with_blinking_ptr(opt_key, opt_index);
        if (ret.first && ret.second)
            break;
    }
    return ret;
}

Field* Tab::get_field(const t_config_option_key& opt_key, Page** selected_page, int opt_index/* = -1*/)
{
    Field* field = nullptr;
    for (auto page : m_pages) {
        field = page->get_field(opt_key, opt_index);
        if (field != nullptr) {
            *selected_page = page.get();
            return field;
        }
    }
    return field;
}

Tab* get_tab_for_option(const std::string& opt_key, Preset::Type type)
{
    if (type == Preset::TYPE_PRINT) {
        if (auto panel = wxGetApp().params_panel()) {
            auto model_tab = dynamic_cast<TabPrintModel*>(panel->get_current_tab());
            if (model_tab && model_tab->has_key(opt_key))
                return model_tab;
        }
    }
    return wxGetApp().get_tab(type);
}

static void update_option_tooltip(Field* field, const wxString& availability)
{
    if (!field || !field->getWindow())
        return;
    wxString tooltip = field->get_tooltip_text(wxEmptyString);
    if (!availability.empty())
        tooltip = availability + "\n\n" + tooltip;
    field->getWindow()->SetToolTip(tooltip);
}

void Tab::toggle_option(const std::string& opt_key, bool toggle, int opt_index, const wxString& reason)
{
    m_option_state_registry.set_enabled(opt_key, toggle, reason);
    if (!m_active_page)
        return;
    Field* field = m_active_page->get_field(opt_key, opt_index);
    if (field)
        field->toggle(toggle);
    update_option_tooltip(field, m_option_state_registry.description(opt_key));
}

void Tab::toggle_line(const std::string &opt_key, bool toggle, int opt_index, const wxString& reason)
{
    m_option_state_registry.set_visible(opt_key, toggle, reason);
    // Apply to every page that owns the option, not just m_active_page. ConfigManipulation runs while
    // each tab updates at preset load, so the Speed Dial sees the same visibility regardless of page.
    for (const PageShp& page : m_pages) {
        if (!page) continue;
        if (Line *line = page->get_line(opt_key, opt_index))
            line->toggle_visible = toggle;
    }
    update_option_tooltip(get_field(opt_key, opt_index), m_option_state_registry.description(opt_key));
};

void Tab::set_option_label(const std::string &opt_key, const wxString &label, int opt_index)
{
    // Same as toggle_line: a runtime rename (brim_width -> "Brim ear radius") must reach every page
    // so the Speed Dial titles the setting before the page has been shown.
    for (const PageShp& page : m_pages) {
        if (!page) continue;
        if (Line *line = page->get_line(opt_key, opt_index))
            line->set_label(label);
    }
}

Tab::SettingRowState Tab::setting_row_state(const std::string &opt_id) const
{
    bool found = false;
    for (const PageShp& page : m_pages) {
        if (!page) continue;
        for (const ConfigOptionsGroupShp& group : page->m_optgroups) {
            if (!group) continue;
            for (const Line& line : group->get_lines()) {
                for (const Option& opt : line.get_options()) {
                    if (opt.opt_id != opt_id)
                        continue;
                    if (line.toggle_visible) // shown on any owning page is enough
                        return {true, line.label, line.label_en, line.get_options().size() > 1};
                    found = true;
                }
            }
        }
    }
    // Never registered on a page -> visible, but with no row label to contribute.
    return {!found, wxString(), wxString(), false};
}

// To be called by custom widgets, load a value into a config,
// update the preset selection boxes (the dirty flags)
// If value is saved before calling this function, put saved_value = true,
// and value can be some random value because in this case it will not been used
void Tab::load_key_value(const std::string& opt_key, const boost::any& value, bool saved_value /*= false*/, int opt_index /*= 0*/)
{
    // A key an editor writes outside a Field still has to reach the publish host's live path: the
    // pre-edit config tells the host which other keys this tab's own handling rewrote alongside it.
    std::optional<DynamicPrintConfig> publish_before;
    if (!saved_value && m_publish_host && m_config != nullptr)
        publish_before = *m_config;
    if (!saved_value) change_opt_value(*m_config, opt_key, value, opt_index);
    if (m_publish_host) {
        // A publish tab stages the value in its private preset: refresh its own rows and marks,
        // and leave the app's presets, dependent tabs and the Plater out of it.
        update_dirty();
        reload_config();
        toggle_options();
        if (m_active_page)
            m_active_page->update_visibility(m_mode, true);
        // toggle_options()/update_visibility() rewritten the lines: re-apply the host's filter.
        notify_rules_applied();
        // No Field draws this value (the ramming parameters' Set button), so this is its only route
        // into the live-edit path: forward it exactly as a field edit, with the keys this tab's own
        // handling rewrote alongside it.
        if (publish_before && m_on_publish_edit)
            m_on_publish_edit(opt_key, value, publish_changed_keys(*publish_before, *m_config), *publish_before);
        return;
    }
    // Mark the print & filament enabled if they are compatible with the currently selected preset.
    if (opt_key == "compatible_printers" || opt_key == "compatible_prints") {
        // Don't select another profile if this profile happens to become incompatible.
        m_preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
    }
    if (m_presets_choice)
        m_presets_choice->update_dirty();
    on_presets_changed();
    update();
}

static wxString support_combo_value_for_config(const DynamicPrintConfig &config, bool is_fff)
{
    const std::string support         = is_fff ? "enable_support"                 : "supports_enable";
    const std::string buildplate_only = is_fff ? "support_on_build_plate_only" : "support_buildplate_only";

    // BBS
#if 0
    return
        ! config.opt_bool(support) ?
            _("None") :
            (is_fff && !config.opt_bool("support_material_auto")) ?
                _("For support enforcers only") :
                (config.opt_bool(buildplate_only) ? _("Support on build plate only") :
                                                    _("Everywhere"));
#else
    if (config.opt_bool(support)) {
         return (config.opt_bool(buildplate_only) ? _("Support on build plate only") : _("Everywhere"));
    } else {
        return _("For support enforcers only");
    }
#endif
}

static wxString pad_combo_value_for_config(const DynamicPrintConfig &config)
{
    return config.opt_bool("pad_enable") ? (config.opt_bool("pad_around_object") ? _("Around object") : _("Below object")) : _("None");
}

// Orca: gives the process columns for tools its profile lacks, e.g. after the extruder count was raised. Every copy the
// edited process is compared with gets the same columns, so they do not show as changes.
static void add_selected_process_columns_for_new_tools(PresetBundle &bundle)
{
    PresetCollection         &prints  = bundle.prints;
    const DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    const bool                saved   = !prints.saved_is_dirty();
    add_process_columns_for_new_tools(prints.get_selected_preset().config, printer);
    if (const Preset *parent = prints.get_selected_preset_parent())
        if (Preset *preset = prints.find_preset(parent->name))
            add_process_columns_for_new_tools(preset->config, printer);
    if (add_process_columns_for_new_tools(prints.get_edited_preset().config, printer) && saved)
        prints.update_saved_preset_from_current_preset();
}

// Rebuilds the variant switch of every tab that has one, e.g. after the extruder count or a nozzle volume type changed.
static void update_all_extruder_variants(int extruder_idx = -1)
{
    for (auto tab : wxGetApp().tabs_list)
        tab->update_extruder_variants(extruder_idx);
    if (auto tab = wxGetApp().plate_tab)
        tab->update_extruder_variants(extruder_idx);
    for (auto tab : wxGetApp().model_tabs_list)
        tab->update_extruder_variants(extruder_idx);
}

void Tab::on_value_change(const std::string& opt_key, const boost::any& value)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    // The private preset's config as it stood before the Tab's own handling of this edit. The field
    // has already written the edited key, so that key is in the snapshot and is never read from it;
    // a derived override that rewrites the config before handing the edit here already opened the
    // snapshot, and this guard reuses it.
    PublishHandlingSnapshot snapshot(*this);

    // Writes this tab owns for the edit, wherever it is hosted: a paired option, a dependent field
    // or a dependent value. App-facing effects are not part of this.
    auto apply_tab_local_writes = [&]() {
        if (opt_key == "bed_exclude_volume_mode" && m_type == Preset::TYPE_PRINTER &&
            m_config->opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode") == BedExcludeVolumeMode::PerExtruder) {
            auto *per_extruder = m_config->option<ConfigOptionStrings>("extruder_bed_exclude_volumes");
            const auto *shared = m_config->option<ConfigOptionString>("bed_exclude_volumes");
            const size_t extruder_count = m_config->option<ConfigOptionFloats>("nozzle_diameter")->size();
            const bool definitions_empty = per_extruder == nullptr ||
                std::all_of(per_extruder->values.begin(), per_extruder->values.end(), [](const std::string &entry) { return entry.empty(); });

            if (definitions_empty && shared != nullptr && extruder_count > 0) {
                const std::string serialized = shared->value;
                const bool valid_shared_definition =
                    is_valid_bed_exclude_volumes_string(serialized, std::numeric_limits<double>::max());
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("extruder_bed_exclude_volumes",
                    new ConfigOptionStrings(std::vector<std::string>(extruder_count, valid_shared_definition ? serialized : std::string{})));
                m_config_manipulation.apply(m_config, &new_conf);
            }
        }

        if (opt_key == "pellet_flow_coefficient")
        {
            double double_value = Preset::convert_pellet_flow_to_filament_diameter(boost::any_cast<double>(value));
            m_config->set_key_value("filament_diameter", new ConfigOptionFloats{double_value});
        }

        if (opt_key == "filament_diameter") {
            double double_value = Preset::convert_filament_diameter_to_pellet_flow(boost::any_cast<double>(value));
            m_config->set_key_value("pellet_flow_coefficient", new ConfigOptionFloats{double_value});
        }

        // BBS set support style to default when support type changes
        // Orca: do this only in simple mode
        if (opt_key == "support_type" && m_mode == comSimple) {
            DynamicPrintConfig new_conf = *m_config;
            new_conf.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(smsDefault));
            m_config_manipulation.apply(m_config, &new_conf);
        }

        // Keep this preset's plugin manifest in sync when a plugin picker changes, so full_config() and
        // save_to_json() always find resolved "name;uuid;capability" references and rebuild it nowhere else.
        // Also drop any plugin config override entries for a capability the change just stopped
        // referencing (e.g. a plugin removed from slicing_pipeline_plugin), so a saved preset never
        // carries configuration for a capability it no longer names. The Configure button is a separate
        // field holding its own cached copy of that value, so it needs to be told explicitly, or it
        // keeps showing the stale count until something else happens to refresh it.
        if (const ConfigOptionDef* opt_def = m_config->def()->get(opt_key);
            opt_def && opt_def->is_plugin_backed()) {
            m_config->update_plugin_manifest();
            const std::string overrides_key = Preset::plugin_overrides_key(m_type);
            if (prune_stale_plugin_overrides(*m_config, overrides_key)) {
                if (Field* overrides_field = get_field(overrides_key))
                    overrides_field->set_value(boost::any(m_config->opt_string(overrides_key)), false);
            }
        }

        if (opt_key == "gcode_flavor" && m_type == Preset::TYPE_PRINTER) {
            if (auto printer_tab = dynamic_cast<TabPrinter*>(this))
                printer_tab->on_gcode_flavor_changed();
        }
        if (opt_key == "compatible_prints")
            this->compatible_widget_reload(m_compatible_prints);
        if (opt_key == "compatible_printers")
            this->compatible_widget_reload(m_compatible_printers);
    };

    if (m_publish_host) {
        // A publish tab stages its edit in its private preset: refresh its own rows and marks and
        // leave the app's presets, dependent tabs, sidebar and the Plater untouched. The keys that
        // handling rewrites here have to reach the host's real preset too, or the row would show
        // one value while the preset (and the exported payload) keeps the old one.
        apply_tab_local_writes();

        if (m_postpone_update_ui)
            return;

        update();
        if (m_active_page)
            m_active_page->update_visibility(m_mode, true);
        m_page_view->GetParent()->Layout();
        // update() may have rewritten dependent values after the edit, so recompute the per-row
        // saved/dirty state from the final private preset: the icon and label then follow the
        // value as they do in the sidebar.
        update_dirty();
        // update()/update_visibility() rewrote the lines: re-apply the host's filter.
        notify_rules_applied();
        // The host applies the edit to the real preset or project at once; the keys this
        // tab's own handling rewrote (a paired option, a validator's correction) go with it, and the
        // pre-edit config tells the host which of them another tab may have changed meanwhile.
        if (m_on_publish_edit && m_publish_handling_before)
            m_on_publish_edit(opt_key, value, publish_changed_keys(*m_publish_handling_before, *m_config),
                              *m_publish_handling_before);
        return;
    }
    // Orca:
    // TODO: Move filament-specific checks to TabFilament::on_value_change()
    // TODO: Move printer-specific checks to TabPrinter::on_value_change()

    if (wxGetApp().plater() == nullptr) {
        return;
    }

    apply_tab_local_writes();

    // The bed-area point option cannot store collision-volume syntax. Offer to
    // copy it to the volume setting while retaining the area's previous value.
    if (opt_key == "bed_exclude_area" && m_type == Preset::TYPE_PRINTER) {
        const std::string *definition = boost::any_cast<std::string>(&value);
        if (definition != nullptr && is_bed_exclusion_volume_syntax(*definition)) {
            const double printable_height = m_config->opt_float("printable_height");
            if (!is_valid_bed_exclude_volumes_string(*definition, printable_height)) {
                show_error(wxGetApp().plater(), _L("Invalid collision volume format. Use XxY, XxY, ... or ZMIN..ZMAX;XxY, XxY, ... and separate multiple volumes with |."));
                reload_config();
                return;
            }

            MessageDialog dialog(
                wxGetApp().plater(),
                _L("This definition contains collision-volume syntax. Add it to the toolhead collision volumes for G-code checking and travel avoidance? The existing excluded bed area will be preserved."),
                _L("Add collision volumes"), wxICON_QUESTION | wxYES | wxNO);
            if (dialog.ShowModal() == wxID_YES) {
                DynamicPrintConfig converted = *m_config;
                append_bed_exclude_volumes(converted, *definition);
                load_config(converted);
                reload_config();
                on_presets_changed();
                wxGetApp().plater()->update();
            } else {
                reload_config();
            }
            return;
        }
    }

    const bool is_fff = supports_printer_technology(ptFFF);
    ConfigOptionsGroup* og_freq_chng_params = wxGetApp().sidebar().og_freq_chng_params(is_fff);
    //BBS: GUI refactor
    if (og_freq_chng_params) {
        if (opt_key == "sparse_infill_density" || opt_key == "pad_enable")
        {
            boost::any val = og_freq_chng_params->get_config_value(*m_config, opt_key);
            og_freq_chng_params->set_value(opt_key, val);
        }

        if (opt_key == "pad_around_object") {
            for (PageShp& pg : m_pages) {
                Field* fld = pg->get_field(opt_key); /// !!! ysFIXME ????
                if (fld) fld->set_value(value, false);
            }
        }

        if (is_fff ?
            (opt_key == "enable_support" || opt_key == "support_type" || opt_key == "support_on_build_plate_only") :
            (opt_key == "supports_enable" || opt_key == "support_buildplate_only"))
            og_freq_chng_params->set_value("support", support_combo_value_for_config(*m_config, is_fff));

        if (!is_fff && (opt_key == "pad_enable" || opt_key == "pad_around_object"))
            og_freq_chng_params->set_value("pad", pad_combo_value_for_config(*m_config));

        if (opt_key == "brim_width")
        {
            bool val = m_config->opt_float("brim_width") > 0.0 ? true : false;
            og_freq_chng_params->set_value("brim", val);
        }
    }

    if (opt_key == "single_extruder_multi_material" || opt_key == "extruders_count" )
        update_wiping_button_visibility();


    if (opt_key == "single_extruder_multi_material"  ){
        wxGetApp().sidebar().show_SEMM_buttons();
        wxGetApp().get_tab(Preset::TYPE_PRINT)->update();
    }

    if(opt_key == "purge_in_prime_tower")
        wxGetApp().get_tab(Preset::TYPE_PRINT)->update();


    if (opt_key == "enable_prime_tower") {
        auto timelapse_type = m_config->option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        bool timelapse_enabled = timelapse_type->value == TimelapseType::tlSmooth;
        if (!boost::any_cast<bool>(value)) {
            // Disabling the prime tower on a multi-nozzle printer degrades quality because nozzle changes rely
            // on it. Gate on any extruder having extruder_max_nozzle_count > 1 so single-nozzle and dual-extruder
            // (H2D, {1,1}) printers keep their exact existing behavior.
            // Orca: gate on any_of(count > 1) rather than the sum of counts >= 2. The sum form would also fire for
            // H2D ({1,1} sums to 2); any_of(>1) preserves H2D's current no-dialog behavior.
            auto *max_nozzle_counts_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
            const bool has_multiple_nozzle = max_nozzle_counts_opt &&
                std::any_of(max_nozzle_counts_opt->values.begin(), max_nozzle_counts_opt->values.end(),
                            [](int v) { return v > 1 && v != ConfigOptionIntsNullable::nil_value(); });
            if (has_multiple_nozzle) {
                MessageDialog dlg(wxGetApp().plater(),
                    _L("Prime tower is required for nozzle changing. There may be flaws on the model without prime tower. Are you sure you want to disable prime tower?"),
                    _L("Warning"), wxICON_WARNING | wxYES | wxNO);
                if (dlg.ShowModal() == wxID_NO) {
                    DynamicPrintConfig new_conf = *m_config;
                    new_conf.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
                    m_config_manipulation.apply(m_config, &new_conf);
                }
            }
        }
        bool enable_wrapping = m_config->option<ConfigOptionBool>("enable_wrapping_detection")->value;
        if (!boost::any_cast<bool>(value) && (timelapse_enabled || enable_wrapping)) {
            bool set_enable_prime_tower = false;
            if (timelapse_enabled) {
                MessageDialog dlg(wxGetApp().plater(), _L("A prime tower is required for smooth timelapse mode. There may be flaws on the model without a prime tower. Are you sure you want to disable the prime tower\?"),
                                  _L("Warning"), wxICON_WARNING | wxYES | wxNO);
                if (dlg.ShowModal() == wxID_NO) {
                    DynamicPrintConfig new_conf = *m_config;
                    new_conf.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
                    m_config_manipulation.apply(m_config, &new_conf);
                    set_enable_prime_tower = true;
                }
            }
            if (enable_wrapping && !set_enable_prime_tower) {
                MessageDialog dlg(wxGetApp().plater(),
                        _L("A prime tower is required for clumping detection. There may be flaws on the model without prime tower. Are you sure you want to disable prime tower?"),
                        _L("Warning"), wxICON_WARNING | wxYES | wxNO);
                if (dlg.ShowModal() == wxID_NO) {
                    DynamicPrintConfig new_conf = *m_config;
                    new_conf.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
                    m_config_manipulation.apply(m_config, &new_conf);
                    set_enable_prime_tower = true;
                }
            }
            wxGetApp().plater()->update();
        }
        bool is_precise_z_height = m_config->option<ConfigOptionBool>("precise_z_height")->value;
        if (boost::any_cast<bool>(value) && is_precise_z_height) {
            MessageDialog dlg(wxGetApp().plater(), _L("Enabling both precise Z height and the prime tower may cause slicing errors. Do you still want to enable?"),
                _L("Warning"), wxICON_WARNING | wxYES | wxNO);
            if (dlg.ShowModal() == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("enable_prime_tower", new ConfigOptionBool(false));
                m_config_manipulation.apply(m_config, &new_conf);
            }
            wxGetApp().plater()->update();
        }
        update_wiping_button_visibility();
    }


    if (opt_key == "single_extruder_multi_material"  ){
        wxGetApp().sidebar().show_SEMM_buttons();
        wxGetApp().get_tab(Preset::TYPE_PRINT)->update();
    }

    if(opt_key == "purge_in_prime_tower")
        wxGetApp().get_tab(Preset::TYPE_PRINT)->update();

    if (opt_key == "enable_wrapping_detection") {
        bool wipe_tower_enabled = m_config->option<ConfigOptionBool>("enable_prime_tower")->value;
        if (boost::any_cast<bool>(value) && !wipe_tower_enabled) {
            MessageDialog dlg(wxGetApp().plater(),
                              _L("A prime tower is required for clumping detection. There may be flaws on the model without prime tower. Do you still want to enable clumping detection?"),
                              _L("Warning"), wxICON_WARNING | wxYES | wxNO);
            if (dlg.ShowModal() == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("enable_wrapping_detection", new ConfigOptionBool(false));
                m_config_manipulation.apply(m_config, &new_conf);
                wxGetApp().plater()->update();
            }
        } else {
            wxGetApp().plater()->update();
        }
    }

    if (opt_key == "precise_z_height") {
        bool wipe_tower_enabled = m_config->option<ConfigOptionBool>("enable_prime_tower")->value;
        if (boost::any_cast<bool>(value) && wipe_tower_enabled) {
            MessageDialog dlg(wxGetApp().plater(), _L("Enabling both precise Z height and the prime tower may cause slicing errors. Do you still want to enable precise Z height?"),
                _L("Warning"), wxICON_WARNING | wxYES | wxNO);
            if (dlg.ShowModal() == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("precise_z_height", new ConfigOptionBool(false));
                m_config_manipulation.apply(m_config, &new_conf);
            }
            wxGetApp().plater()->update();
        }
    }

    // reload scene to update timelapse wipe tower
    if (opt_key == "timelapse_type") {
        // Smooth timelapse parks the nozzle on the prime tower every layer, so it needs a tower on
        // every layer. That is exactly what "No sparse layers" removes, and with both on the tower is
        // planned full height and then dropped on emission. Drop "No sparse layers" and tell the user.
        if (boost::any_cast<int>(value) == (int) TimelapseType::tlSmooth && m_config->opt_bool("wipe_tower_no_sparse_layers")) {
            MessageDialog dlg(wxGetApp().plater(),
                              _L("Smooth timelapse needs a prime tower on every layer, which is not compatible with \"No sparse layers\". "
                                 "\"No sparse layers\" has been turned off."),
                              _L("Warning"), wxICON_WARNING | wxOK);
            dlg.ShowModal();
            DynamicPrintConfig new_conf = *m_config;
            new_conf.set_key_value("wipe_tower_no_sparse_layers", new ConfigOptionBool(false));
            m_config_manipulation.apply(m_config, &new_conf);
        }

        bool wipe_tower_enabled = m_config->option<ConfigOptionBool>("enable_prime_tower")->value;
        if (!wipe_tower_enabled && boost::any_cast<int>(value) == (int)TimelapseType::tlSmooth) {
            MessageDialog dlg(wxGetApp().plater(), _L("A prime tower is required for smooth timelapse mode. There may be flaws on the model without prime tower. Do you want to enable the prime tower\?"),
                              _L("Warning"), wxICON_WARNING | wxYES | wxNO);
            if (dlg.ShowModal() == wxID_YES) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
                m_config_manipulation.apply(m_config, &new_conf);
                wxGetApp().plater()->update();
            }
        } else {
            wxGetApp().plater()->update();
        }
    }

    // Mirror of the timelapse_type branch above: enabling "No sparse layers" while smooth timelapse
    // is active would leave the tower on every layer anyway, so fall back to traditional timelapse.
    if (opt_key == "wipe_tower_no_sparse_layers" && boost::any_cast<bool>(value)) {
        auto timelapse_type = m_config->option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        if (timelapse_type && timelapse_type->value == TimelapseType::tlSmooth) {
            MessageDialog dlg(wxGetApp().plater(),
                              _L("\"No sparse layers\" is not compatible with smooth timelapse, which needs a prime tower on every layer. "
                                 "Timelapse has been switched to traditional mode."),
                              _L("Warning"), wxICON_WARNING | wxOK);
            dlg.ShowModal();
            DynamicPrintConfig new_conf = *m_config;
            new_conf.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(TimelapseType::tlTraditional));
            m_config_manipulation.apply(m_config, &new_conf);
            wxGetApp().plater()->update();
        }
    }

    if (opt_key == "print_sequence" && m_config->opt_enum<PrintSequence>("print_sequence") == PrintSequence::ByObject) {
        auto printer_structure_opt = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnum<PrinterStructure>>("printer_structure");
        if (printer_structure_opt && printer_structure_opt->value == PrinterStructure::psI3) {
            wxString msg_text = _(L("The current printer does not support timelapse in Traditional Mode when printing By-Object."));
            msg_text += "\n\n" + _(L("Still print by object?"));

            MessageDialog dialog(wxGetApp().plater(), msg_text, "", wxICON_WARNING | wxYES | wxNO);
            auto          answer = dialog.ShowModal();
            if (answer == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("print_sequence", new ConfigOptionEnum<PrintSequence>(PrintSequence::ByLayer));
                m_config_manipulation.apply(m_config, &new_conf);
                wxGetApp().plater()->update();
            }
        }
    }

    if (opt_key == "support_filament") {
        int filament_id           = m_config->opt_int("support_filament") - 1; // the displayed id is based from 1, while internal id is based from 0
        int interface_filament_id = m_config->opt_int("support_interface_filament") - 1;
        if (is_support_filament(filament_id, false) && !is_soluble_filament(filament_id) && !has_filaments({"TPU", "TPU-AMS"})) {
            wxString           msg_text = _L("Non-soluble support materials are not recommended for support base.\n"
                                                       "Are you sure to use them for support base?\n");
            MessageDialog      dialog(wxGetApp().plater(), msg_text, "", wxICON_WARNING | wxYES | wxNO);
            DynamicPrintConfig new_conf = *m_config;
            if (dialog.ShowModal() == wxID_NO) {
                new_conf.set_key_value("support_filament", new ConfigOptionInt(0));
                m_config_manipulation.apply(m_config, &new_conf);
                on_value_change(opt_key, 0);
            }
            wxGetApp().plater()->update();
        }
    }

    // BBS popup a message to ask the user to set optimum parameters for support interface if support materials are used
    if (opt_key == "support_interface_filament") {
        int filament_id           = m_config->opt_int("support_filament") - 1;
        int interface_filament_id = m_config->opt_int("support_interface_filament") - 1; // the displayed id is based from 1, while internal id is based from 0
        if ((is_support_filament(interface_filament_id, false) &&
             !(m_config->opt_float("support_top_z_distance") == 0 && m_config->opt_float("support_interface_spacing") == 0 &&
               m_config->opt_enum<SupportMaterialInterfacePattern>("support_interface_pattern") == SupportMaterialInterfacePattern::smipRectilinearInterlaced)) ||
            (is_soluble_filament(interface_filament_id) && !is_soluble_filament(filament_id))) {
            wxString msg_text;
            if (!is_soluble_filament(interface_filament_id)) {
                msg_text = _L("When using support material for the support interface, we recommend the following settings:\n"
                              "0 top Z distance, 0 interface spacing, interlaced rectilinear pattern and disable independent support layer height.");
                msg_text += "\n\n" + _L("Change these settings automatically\?\nYes - Change these settings automatically.\nNo  - Do not change these settings for me.");
            } else {
                msg_text = _L("When using soluble material for the support interface, we recommend the following settings:\n"
                              "0 top Z distance, 0 interface spacing, interlaced rectilinear pattern, disable independent support layer height "
                              "and use soluble materials for both support interface and support base.");
                msg_text += "\n\n" + _L("Change these settings automatically\?\nYes - Change these settings automatically.\nNo  - Do not change these settings for me.");
            }
            MessageDialog      dialog(wxGetApp().plater(), msg_text, _L("Suggestion"), wxICON_WARNING | wxYES | wxNO);
            DynamicPrintConfig new_conf = *m_config;
            if (dialog.ShowModal() == wxID_YES) {
                auto &filament_presets = Slic3r::GUI::wxGetApp().preset_bundle->filament_presets;
                auto &filaments        = Slic3r::GUI::wxGetApp().preset_bundle->filaments;
                Slic3r::Preset *filament         = filaments.find_preset(filament_presets[interface_filament_id]);
                std::string     filament_type    = filament->config.option<ConfigOptionStrings>("filament_type")->values[0];

                new_conf.set_key_value("support_top_z_distance", new ConfigOptionFloat(0));
                new_conf.set_key_value("support_interface_spacing", new ConfigOptionFloat(0));
                new_conf.set_key_value("support_interface_pattern", new ConfigOptionEnum<SupportMaterialInterfacePattern>(SupportMaterialInterfacePattern::smipRectilinearInterlaced));
                new_conf.set_key_value("independent_support_layer_height", new ConfigOptionBool(false));
                if ((filament_type == "PLA" && has_filaments({"TPU", "TPU-AMS"})) || (is_soluble_filament(interface_filament_id) && !is_soluble_filament(filament_id)))
                    new_conf.set_key_value("support_filament", new ConfigOptionInt(interface_filament_id + 1));
                m_config_manipulation.apply(m_config, &new_conf);
            }
            wxGetApp().plater()->update();
        }
    }

    if(opt_key == "make_overhang_printable"){
        if(m_config->opt_bool("make_overhang_printable")){
            wxString msg_text = _(
                L("Enabling this option will modify the model's shape. If your print requires precise dimensions or is part of an "
                  "assembly, it's important to double-check whether this change in geometry impacts the functionality of your print."));
            msg_text += "\n\n" + _(L("Are you sure you want to enable this option?"));
            MessageDialog dialog(wxGetApp().plater(), msg_text, "", wxICON_WARNING | wxYES | wxNO);
            dialog.SetButtonLabel(wxID_YES, _L("Enable"));
            dialog.SetButtonLabel(wxID_NO, _L("Cancel"));
            if (dialog.ShowModal() == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("make_overhang_printable", new ConfigOptionBool(false));
                m_config_manipulation.apply(m_config, &new_conf);
                wxGetApp().plater()->update();
            }
        }
    }

    if (opt_key == "sparse_infill_rotate_template") {
        // Orca: show warning dialog if rotate template for solid infill if not support
        const auto _sparse_infill_pattern = m_config->option<ConfigOptionEnum<InfillPattern>>("sparse_infill_pattern")->value;
        bool       is_safe_to_rotate      = _sparse_infill_pattern == ipRectilinear || _sparse_infill_pattern == ipLine ||
                                 _sparse_infill_pattern == ipZigZag || _sparse_infill_pattern == ipCrossZag ||
                                 _sparse_infill_pattern == ipLockedZag;

        auto new_value = boost::any_cast<std::string>(value);
        is_safe_to_rotate = is_safe_to_rotate || new_value.empty();
        const bool had_previous_value = !m_last_sparse_infill_rotate_template_value.empty();

        if (!is_safe_to_rotate && !had_previous_value) {
            wxString msg_text = _(
                L("Infill patterns are typically designed to handle rotation automatically to ensure proper printing and achieve their "
                  "intended effects (e.g., Gyroid, Cubic). Rotating the current sparse infill pattern may lead to insufficient support. "
                  "Please proceed with caution and thoroughly check for any potential printing issues. "
                  "Are you sure you want to enable this option?"));
            msg_text += "\n\n" + _(L("Are you sure you want to enable this option?"));
            MessageDialog dialog(wxGetApp().plater(), msg_text, "", wxICON_WARNING | wxYES | wxNO);
            dialog.SetButtonLabel(wxID_YES, _L("Enable"));
            dialog.SetButtonLabel(wxID_NO, _L("Cancel"));
            if (dialog.ShowModal() == wxID_NO) {
                DynamicPrintConfig new_conf = *m_config;
                new_conf.set_key_value("sparse_infill_rotate_template", new ConfigOptionString(""));
                m_config_manipulation.apply(m_config, &new_conf);
                wxGetApp().plater()->update();
            }
        }

        m_last_sparse_infill_rotate_template_value = m_config->opt_string("sparse_infill_rotate_template");
    }

    if (opt_key == "layer_height") {
        if (m_config_manipulation.check_layer_height(m_config))
            wxGetApp().plater()->update();
    }

    std::string opt_key_without_idx = opt_key.substr(0, opt_key.find('#'));

    if (opt_key_without_idx == "long_retractions_when_cut") {
        unsigned char activate = boost::any_cast<unsigned char>(value);
        if (activate == 1) {
            MessageDialog dialog(wxGetApp().plater(),
                _L("Experimental feature: Retracting and cutting off the filament at a greater distance during filament changes to minimize flush. "
                    "Although it can notably reduce flush, it may also elevate the risk of nozzle clogs or other printing complications."), "", wxICON_WARNING | wxOK);
            dialog.ShowModal();
        }
        if (wxGetApp().app_config->get("auto_calculate_flush") == "all"){
            wxGetApp().plater()->sidebar().auto_calc_flushing_volumes(-1);
        }
    }

    if (opt_key == "filament_long_retractions_when_cut"){
        unsigned char activate = boost::any_cast<unsigned char>(value);
        if (activate == 1) {
            MessageDialog dialog(wxGetApp().plater(),
                _L("Experimental feature: Retracting and cutting off the filament at a greater distance during filament changes to minimize flush. "
                   "Although it can notably reduce flush, it may also elevate the risk of nozzle clogs or other printing complications. "
                   "Please use with the latest printer firmware."), "", wxICON_WARNING | wxOK);
            dialog.ShowModal();
        }
        if (wxGetApp().app_config->get("auto_calculate_flush") == "all"){
            wxGetApp().plater()->sidebar().auto_calc_flushing_volumes(-1);
        }
    }


    // Orca: the filament slot list is independent of the extruder count, so changing the number
    // of tools must not add or delete filament slots. Add/delete live in the sidebar (with their
    // own >= 1 and MAXIMUM_EXTRUDER_NUMBER bounds) and only the user changes the slot list.

    //Orca: disable purge_in_prime_tower if single_extruder_multi_material is disabled
    if (opt_key == "single_extruder_multi_material" && m_config->opt_bool("single_extruder_multi_material") == false){
        DynamicPrintConfig new_conf = *m_config;
        new_conf.set_key_value("purge_in_prime_tower", new ConfigOptionBool(false));
        m_config_manipulation.apply(m_config, &new_conf);
    }

    if (opt_key.find("nozzle_volume_type") != std::string::npos) {
        int extruder_idx = std::atoi(opt_key.substr(opt_key.find_last_of('#') + 1).c_str());
        update_all_extruder_variants(extruder_idx);
        if (wxGetApp().app_config->get("auto_calculate_flush") == "all") {
            wxGetApp().plater()->sidebar().auto_calc_flushing_volumes(-1,extruder_idx);
        }
    }

    // Orca: allow different layer height for non-bbl printers
    // TODO: allow this for BBL printers too?
    if (m_preset_bundle->get_printer_extruder_count() > 1 && m_preset_bundle->is_bbl_vendor()) {
        int extruder_idx = std::atoi(opt_key.substr(opt_key.find_last_of('#') + 1).c_str());
        if (opt_key.find("min_layer_height") != std::string::npos) {
            auto min_layer_height_from_nozzle = m_preset_bundle->full_config().option<ConfigOptionFloats>("min_layer_height")->values;
            if (extruder_idx < min_layer_height_from_nozzle.size()) {
                double value = min_layer_height_from_nozzle[extruder_idx];
                std::fill(min_layer_height_from_nozzle.begin(), min_layer_height_from_nozzle.end(), value);
            }
            auto new_conf = *m_config;
            new_conf.set_key_value("min_layer_height", new ConfigOptionFloats(min_layer_height_from_nozzle));
            m_config_manipulation.apply(m_config, &new_conf);
        }
        else if (opt_key.find("max_layer_height") != std::string::npos) {
            auto max_layer_height_from_nozzle = m_preset_bundle->full_config().option<ConfigOptionFloats>("max_layer_height")->values;
            if (extruder_idx < max_layer_height_from_nozzle.size()) {
                double value = max_layer_height_from_nozzle[extruder_idx];
                std::fill(max_layer_height_from_nozzle.begin(), max_layer_height_from_nozzle.end(), value);
            }
            auto new_conf = *m_config;
            new_conf.set_key_value("max_layer_height", new ConfigOptionFloats(max_layer_height_from_nozzle));
            m_config_manipulation.apply(m_config, &new_conf);
        }
    }

    if (opt_key == "parallel_printheads_count" || opt_key == "parallel_printheads_bed_exclude_areas") {
        if (m_config->opt_bool("support_parallel_printheads")) {
            const int count = opt_key == "parallel_printheads_count" ? boost::any_cast<int>(value) : m_config->opt_int("parallel_printheads_count");
            if (auto *field = this->get_field("bed_exclude_area")) {
                wxString exclude_area;
                if (count > 0) {
                    if (const auto *areas = m_config->option<ConfigOptionStrings>("parallel_printheads_bed_exclude_areas");
                        areas != nullptr) {
                        const size_t index = static_cast<size_t>(count - 1);
                        if (index < areas->values.size())
                            exclude_area = wxString::FromUTF8(areas->values[index]);
                    }
                }

                field->set_value(exclude_area, true);
                field->propagate_value();
            }
        }
    }

    if (m_postpone_update_ui) {
        // It means that not all values are rolled to the system/last saved values jet.
        // And call of the update() can causes a redundant check of the config values,
        return;
    }

    update();
    if(m_active_page)
        m_active_page->update_visibility(m_mode, true);
    m_page_view->GetParent()->Layout();

    // ORCA also update states of plates for plates toolbar. same method exist on Plater::priv::on_select_preset()
    auto* plater = wxGetApp().plater();
    auto& plate_list = plater->get_partplate_list();
    if (!plater->editing().loading()) {
        if (plate_list.independent_setups())
            plate_list.get_curr_plate()->update_slice_result_valid_state(false);
        else
            for (auto plate : plate_list.get_plate_list())
                plate->update_slice_result_valid_state(false);
    }
}

void Tab::show_timelapse_warning_dialog() {
    if (!m_is_timelapse_wipe_tower_already_prompted) {
        wxString      msg_text = _(L("When recording timelapse without toolhead, it is recommended to add a \"Timelapse Wipe Tower\" "
                                "by right-click the empty position of build plate and choose \"Add Primitive\"->\"Timelapse Wipe Tower\"."));
        msg_text += "\n";
        MessageDialog dialog(nullptr, msg_text, "", wxICON_WARNING | wxOK);
        dialog.ShowModal();
        m_is_timelapse_wipe_tower_already_prompted = true;
    }
}

// Show/hide the 'purging volumes' button
void Tab::update_wiping_button_visibility() {
    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptSLA)
        return; // ys_FIXME
    // Orca: it's not used
    //
    // bool wipe_tower_enabled = dynamic_cast<ConfigOptionBool*>(  (m_preset_bundle->prints.get_edited_preset().config  ).option("enable_prime_tower"))->value;
    // bool multiple_extruders = dynamic_cast<ConfigOptionFloats*>((m_preset_bundle->printers.get_edited_preset().config).option("nozzle_diameter"))->values.size() > 1;
    // auto wiping_dialog_button = wxGetApp().sidebar().get_wiping_dialog_button();
    // if (wiping_dialog_button) {
    //     wiping_dialog_button->Show(wipe_tower_enabled && multiple_extruders);
    //     wiping_dialog_button->GetParent()->Layout();
    // }

}

void Tab::activate_option(const std::string& opt_key, const wxString& category)
{
    wxString page_title = translate_category(category, m_type);

    auto cur_item = m_tabctrl->GetFirstVisibleItem();
    if (cur_item < 0)
        return;

    // We should to activate a tab with searched option, if it doesn't.
    // And do it before finding of the cur_item to avoid a case when Tab isn't activated jet and all treeItems are invisible
    //BBS: GUI refactor
    //wxGetApp().mainframe->select_tab(this);
    wxGetApp().mainframe->select_tab((wxPanel*)m_parent);

    while (cur_item >= 0) {
        if (page_title.empty()) {
            bool has = false;
            for (auto &g : m_pages[cur_item]->m_optgroups) {
                for (auto &l : g->get_lines()) {
                    for (auto &o : l.get_options()) { if (o.opt.opt_key == opt_key) { has = true; break; } }
                    if (has) break;
                }
                if (has) break;
            }
            if (!has) {
                cur_item = m_tabctrl->GetNextVisible(cur_item);
                continue;
            }
        } else {
            auto title = m_tabctrl->GetItemText(cur_item);
            if (page_title != title) {
                cur_item = m_tabctrl->GetNextVisible(cur_item);
                continue;
            }
        }

        m_tabctrl->SelectItem(cur_item);
        break;
    }

    // The registry holds what the rules decided when a page was last shown, for the extruder shown
    // then. Rerun the rules of the page now selected, so the check reflects the current configuration.
    if (m_active_page && m_active_page->title() != "Dependencies")
        toggle_options();
    const std::string key = opt_key.substr(0, opt_key.find('#'));
    if (m_option_state_registry.hidden_reason(key)) {
        const wxString description = m_option_state_registry.description(key);
        wxGetApp().CallAfter([description] {
            if (!wxGetApp().is_closing())
                show_info(wxGetApp().mainframe, description, _L("Setting unavailable"));
        });
        return;
    }

    auto set_focus = [](wxWindow* win) {
        win->SetFocus();
#ifdef WIN32
        if (wxTextCtrl* text = dynamic_cast<wxTextCtrl*>(win))
            text->SetSelection(-1, -1);
        else if (wxSpinCtrl* spin = dynamic_cast<wxSpinCtrl*>(win))
            spin->SetSelection(-1, -1);
#endif // WIN32
    };

    Field* field = get_field(opt_key);

    // focused selected field
    if (field) {
        set_focus(field->getWindow());
        if (!field->getWindow()->HasFocus()) {
            wxScrollEvent evt(wxEVT_SCROLL_CHANGED);
            evt.SetEventObject(field->getWindow());
            wxPostEvent(m_page_view, evt);
        }
    }
    else if (category == "Single extruder MM setup") {
       // When we show and hide "Single extruder MM setup" page,
       // related options are still in the search list
       // So, let's hightlighte a "single_extruder_multi_material" option,
       // as a "way" to show hidden page again
       field = get_field("single_extruder_multi_material");
       if (field)
           set_focus(field->getWindow());
    }

    m_highlighter.init(get_custom_ctrl_with_blinking_ptr(opt_key));
}

void Tab::apply_searcher()
{
    wxGetApp().sidebar().get_searcher().apply(m_config, m_type, m_mode);
}

void Tab::cache_config_diff(const std::vector<std::string>& selected_options, const DynamicPrintConfig* config/* = nullptr*/)
{
    const DynamicPrintConfig& source = config ? *config : m_presets->get_edited_preset().config;
    m_cache_options = selected_options;
    m_cache_config.apply_only(source, selected_options);
    // Bed files from printer asset packs travel with their packs' manifest entries, so the target can
    // name packs that are not installed here (apply_config_from_cache).
    m_cache_printer_plugins.reset();
    const bool moves_bed_files = std::any_of(selected_options.begin(), selected_options.end(), [](const std::string& key) {
        return key == "bed_custom_texture" || key == "bed_custom_model";
    });
    if (m_type == Preset::TYPE_PRINTER && moves_bed_files)
        if (const auto* manifest = source.option<ConfigOptionStrings>("printer_plugins"))
            m_cache_printer_plugins = *manifest;
}

void Tab::apply_config_from_cache()
{
    bool was_applied = false;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": enter");
    // check and apply extruders count for printer preset
    if (m_type == Preset::TYPE_PRINTER)
        was_applied = static_cast<TabPrinter*>(this)->apply_extruder_cnt_from_cache();

    if (!m_cache_config.empty()) {
        DynamicPrintConfig& edited = m_presets->get_edited_preset().config;
        edited.apply_only(m_cache_config, m_cache_options);
        // Name the packs the transferred bed files come from, so the notices and the saved manifest match.
        if (m_cache_printer_plugins)
            update_printer_asset_plugins(edited, &*m_cache_printer_plugins);
        m_cache_config.clear();
        m_cache_options.clear();
        m_cache_printer_plugins.reset();

        was_applied = true;
    }

    if (was_applied)
        update_dirty();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": exit, was_applied=%1%")%was_applied;
}

// Call a callback to update the selection of presets on the plater:
// To update the content of the selection boxes,
// to update the filament colors of the selection boxes,
// to update the "dirty" flags of the selection boxes,
// to update number of "filament" selection boxes when the number of extruders change.
void Tab::on_presets_changed(bool refresh_sidebar)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    if (wxGetApp().plater() == nullptr)
        return;

    // Instead of PostEvent (EVT_TAB_PRESETS_CHANGED) just call update_presets
    if (refresh_sidebar)
        wxGetApp().plater()->sidebar().update_presets(m_type);
    else
        wxGetApp().plater()->sidebar().update_settings_scope();

    // Check if printer agent needs switching
    if (m_type == Preset::TYPE_PRINTER) {
        wxGetApp().switch_printer_agent();

        // Trigger per-vendor preset update check
        const Preset& printer_preset = m_preset_bundle->printers.get_edited_preset();
        if (printer_preset.vendor) {
            wxGetApp().get_preset_updater()->check_vendor_update(printer_preset.vendor->id);
        }
    }

    bool is_bbl_vendor_preset = m_preset_bundle->is_bbl_vendor();
    if (is_bbl_vendor_preset) {
        wxGetApp().plater()->get_partplate_list().set_render_option(true, true);
        if (m_preset_bundle->printers.get_edited_preset().has_cali_lines(wxGetApp().preset_bundle)) {
            wxGetApp().plater()->get_partplate_list().set_render_cali(true);
        } else {
            wxGetApp().plater()->get_partplate_list().set_render_cali(false);
        }
    } else {
        wxGetApp().plater()->get_partplate_list().set_render_option(false, true);
        wxGetApp().plater()->get_partplate_list().set_render_cali(false);
    }

    // Printer selected at the Printer tab, update "compatible" marks at the print and filament selectors.
    for (auto t: m_dependent_tabs)
    {
        Tab* tab = wxGetApp().get_tab(t);
        // If the printer tells us that the print or filament/sla_material preset has been switched or invalidated,
        // refresh the print or filament/sla_material tab page.
        // But if there are options, moved from the previously selected preset, update them to edited preset
        tab->apply_config_from_cache();
        tab->load_current_preset();
    }
    // clear m_dependent_tabs after first update from select_preset()
    // to avoid needless preset loading from update() function
    m_dependent_tabs.clear();

    wxGetApp().plater()->update_project_dirty_from_presets();

    // ORCA also update states of plates for plates toolbar. same method exist on Plater::priv::on_select_preset()
    auto* plater = wxGetApp().plater();
    auto& plate_list = plater->get_partplate_list();
    if (!plater->editing().loading()) {
        if (plate_list.independent_setups())
            plate_list.get_curr_plate()->update_slice_result_valid_state(false);
        else
            for (auto plate : plate_list.get_plate_list())
                plate->update_slice_result_valid_state(false);
    }
}

void Tab::build_preset_description_line(ConfigOptionsGroup* optgroup)
{
    auto description_line = [this](wxWindow* parent) {
        return description_line_widget(parent, &m_parent_preset_description_line);
    };

    auto detach_preset_btn = [this](wxWindow* parent) {
        m_detach_preset_btn = new ScalableButton(parent, wxID_ANY, "lock_normal", "",
                                                 wxDefaultSize, wxDefaultPosition, wxBU_LEFT | wxBU_EXACTFIT, true);
        ScalableButton* btn = m_detach_preset_btn;
        btn->SetFont(Slic3r::GUI::wxGetApp().normal_font());

        auto sizer = new wxBoxSizer(wxHORIZONTAL);
        sizer->Add(btn);

        btn->Bind(wxEVT_BUTTON, [this, parent](wxCommandEvent&)
        {
        	bool system = m_presets->get_edited_preset().is_system;
        	bool dirty  = m_presets->get_edited_preset().is_dirty;
            wxString msg_text = system ?
            	_(L("A copy of the current system preset will be created, which will be detached from the system preset.")) :
                _(L("The current custom preset will be detached from the parent system preset."));
            if (dirty) {
	            msg_text += "\n\n";
            	msg_text += _(L("Modifications to the current profile will be saved."));
            }
            msg_text += "\n\n";
            msg_text += _(L("This action is not revertible.\nDo you want to proceed?"));

            //wxMessageDialog dialog(parent, msg_text, _(L("Detach preset")), wxICON_WARNING | wxYES_NO | wxCANCEL);
            MessageDialog dialog(parent, msg_text, _(L("Detach preset")), wxICON_WARNING | wxYES_NO | wxCANCEL);
            if (dialog.ShowModal() == wxID_YES)
                save_preset(m_presets->get_edited_preset().is_system ? std::string() : m_presets->get_edited_preset().name, true);
        });

        btn->Hide();

        return sizer;
    };

    Line line = Line{ "", "" };
    line.full_width = 1;

    line.append_widget(description_line);
    line.append_widget(detach_preset_btn);
    optgroup->append_line(line);
}

void Tab::update_preset_description_line()
{
    const Preset* parent = m_presets->get_selected_preset_parent();
    const Preset& preset = m_presets->get_edited_preset();

    wxString description_line;

    if (preset.is_default) {
        description_line = _(L("This is a default preset."));
    } else if (preset.is_system) {
        description_line = _(L("This is a system preset."));
    } else if (parent == nullptr) {
        description_line = _(L("Current preset is inherited from the default preset."));
    } else {
        std::string name = parent->name;
        boost::replace_all(name, "&", "&&");
        description_line = _(L("Current preset is inherited from")) + ":\n\t" + from_u8(name);
    }

    if (preset.is_default || preset.is_system)
        description_line += "\n\t" + _(L("It can't be deleted or modified.")) +
                            "\n\t" + _(L("Any modifications should be saved as a new preset inherited from this one.")) +
                            "\n\t" + _(L("To do that please specify a new name for the preset."));

    if (parent && parent->vendor)
    {
        description_line += "\n\n" + _(L("Additional information:")) + "\n";
        description_line += "\t" + _(L("vendor")) + ": " + (m_type == Slic3r::Preset::TYPE_PRINTER ? "\n\t\t" : "") + parent->vendor->name +
                            // TRN Short for "version"
                            ", " + _L("ver") + ": " + parent->vendor->config_version.to_string();
        if (m_type == Slic3r::Preset::TYPE_PRINTER) {
            const std::string &printer_model = preset.config.opt_string("printer_model");
            if (! printer_model.empty())
                description_line += "\n\n\t" + _(L("printer model")) + ": \n\t\t" + printer_model;
            switch (preset.printer_technology()) {
            case ptFFF:
            {
                //FIXME add prefered_sla_material_profile for SLA
                const std::string              &default_print_profile = preset.config.opt_string("default_print_profile");
                const std::vector<std::string> &default_filament_profiles = preset.config.option<ConfigOptionStrings>("default_filament_profile")->values;
                if (!default_print_profile.empty())
                    description_line += "\n\n\t" + _(L("default print profile")) + ": \n\t\t" + default_print_profile;
                if (!default_filament_profiles.empty())
                {
                    description_line += "\n\n\t" + _(L("default filament profile")) + ": \n\t\t";
                    for (auto& profile : default_filament_profiles) {
                        if (&profile != &*default_filament_profiles.begin())
                            description_line += ", ";
                        description_line += profile;
                    }
                }
                break;
            }
            case ptSLA:
            {
                //FIXME add prefered_sla_material_profile for SLA
                const std::string &default_sla_material_profile = preset.config.opt_string("default_sla_material_profile");
                if (!default_sla_material_profile.empty())
                    description_line += "\n\n\t" + _(L("default SLA material profile")) + ": \n\t\t" + default_sla_material_profile;

                const std::string &default_sla_print_profile = preset.config.opt_string("default_sla_print_profile");
                if (!default_sla_print_profile.empty())
                    description_line += "\n\n\t" + _(L("default SLA print profile")) + ": \n\t\t" + default_sla_print_profile;
                break;
            }
            default: break;
            }
        }
        else if (!preset.alias.empty())
        {
            description_line += "\n\n\t" + _(L("full profile name"))     + ": \n\t\t" + preset.name;
            description_line += "\n\t"   + _(L("symbolic profile name")) + ": \n\t\t" + preset.alias;
        }
    }

    m_parent_preset_description_line->SetText(description_line, false);

    if (m_detach_preset_btn)
        m_detach_preset_btn->Show(parent && parent->is_system && !preset.is_default);
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();
}

void Tab::update_frequently_changed_parameters()
{
    const bool is_fff = supports_printer_technology(ptFFF);
    auto og_freq_chng_params = wxGetApp().sidebar().og_freq_chng_params(is_fff);
    if (!og_freq_chng_params) return;

    og_freq_chng_params->set_value("support", support_combo_value_for_config(*m_config, is_fff));
    if (! is_fff)
        og_freq_chng_params->set_value("pad", pad_combo_value_for_config(*m_config));

    const std::string updated_value_key = is_fff ? "sparse_infill_density" : "pad_enable";

    const boost::any val = og_freq_chng_params->get_config_value(*m_config, updated_value_key);
    og_freq_chng_params->set_value(updated_value_key, val);

    if (is_fff)
    {
        og_freq_chng_params->set_value("brim", bool(m_config->opt_float("brim_width") > 0.0));
        update_wiping_button_visibility();
    }
}

//BBS: BBS new parameter list
void TabPrint::build()
{
    if (PresetCollection *presets = publish_presets())
        m_presets = presets;
    else if (m_presets == nullptr)
        m_presets = &m_preset_bundle->prints;
    load_initial_data();

    auto page = add_options_page(L("Quality"), "custom-gcode_quality"); // ORCA: icon only visible on placeholders
        auto optgroup = page->new_optgroup(L("Layer height"), L"param_layer_height");
        optgroup->append_single_option_line("layer_height","quality_settings_layer_height");
        optgroup->append_single_option_line("initial_layer_print_height","quality_settings_layer_height");
        optgroup->append_single_option_line("enable_mixed_color_sublayer");

        optgroup = page->new_optgroup(L("Line width"), L"param_line_width");
        optgroup->append_single_option_line("line_width","quality_settings_line_width");
        optgroup->append_single_option_line("initial_layer_line_width","quality_settings_line_width#first-layer");
        optgroup->append_single_option_line("outer_wall_line_width","quality_settings_line_width#outer-wall");
        optgroup->append_single_option_line("inner_wall_line_width","quality_settings_line_width#inner-wall");
        optgroup->append_single_option_line("top_surface_line_width","quality_settings_line_width#top-surface");
        optgroup->append_single_option_line("sparse_infill_line_width","quality_settings_line_width#sparse-infill");
        optgroup->append_single_option_line("internal_solid_infill_line_width","quality_settings_line_width#internal-solid-infill");
        optgroup->append_single_option_line("support_line_width","quality_settings_line_width#support");
        optgroup->append_single_option_line("bridge_line_width","quality_settings_line_width#bridge");

        optgroup = page->new_optgroup(L("Seam"), L"param_seam");
        optgroup->append_single_option_line("seam_position", "quality_settings_seam#seam-position");
        optgroup->append_single_option_line("staggered_inner_seams", "quality_settings_seam#staggered-inner-seams");
        optgroup->append_single_option_line("seam_gap","quality_settings_seam#seam-gap");
        optgroup->append_single_option_line("seam_slope_type", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_conditional", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("scarf_angle_threshold", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("scarf_overhang_threshold", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("scarf_joint_speed", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_start_height", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_entire_loop", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_min_length", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_steps", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("scarf_joint_flow_ratio", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("seam_slope_inner_walls", "quality_settings_seam#scarf-joint-seam");
        optgroup->append_single_option_line("role_based_wipe_speed","quality_settings_seam#role-based-wipe-speed");
        optgroup->append_single_option_line("wipe_speed", "quality_settings_seam#wipe-speed");
        optgroup->append_single_option_line("wipe_on_loops","quality_settings_seam#wipe-on-loop-inward-movement");
        optgroup->append_single_option_line("wipe_inward", "quality_settings_seam#wipe-inward");
        optgroup->append_single_option_line("wipe_inward_distance", "quality_settings_seam#wipe-inward");
        optgroup->append_single_option_line("wipe_before_external_loop","quality_settings_seam#wipe-before-external");
        optgroup->append_single_option_line("retract_after_outer_wall", "quality_settings_seam#retract-after-outer-wall");


        optgroup = page->new_optgroup(L("Precision"), L"param_precision");
        optgroup->append_single_option_line("slice_closing_radius", "quality_settings_precision#slice-gap-closing-radius");
        optgroup->append_single_option_line("resolution", "quality_settings_precision#resolution");
        optgroup->append_single_option_line("enable_arc_fitting", "quality_settings_precision#arc-fitting");
        optgroup->append_single_option_line("xy_hole_compensation", "quality_settings_precision#x-y-compensation");
        optgroup->append_single_option_line("xy_contour_compensation", "quality_settings_precision#x-y-compensation");
        optgroup->append_single_option_line("elefant_foot_compensation", "quality_settings_precision#elephant-foot-compensation");
        optgroup->append_single_option_line("elefant_foot_layers_density", "quality_settings_precision#elephant-foot-compensation-density");
        optgroup->append_single_option_line("elefant_foot_compensation_layers", "quality_settings_precision#elephant-foot-compensation");
        optgroup->append_single_option_line("precise_outer_wall", "quality_settings_precision#precise-wall");
        optgroup->append_single_option_line("precise_z_height", "quality_settings_precision#precise-z-height");
        optgroup->append_single_option_line("hole_to_polyhole", "quality_settings_precision#polyholes");
        optgroup->append_single_option_line("hole_to_polyhole_threshold", "quality_settings_precision#polyhole-detection-margin");
        optgroup->append_single_option_line("hole_to_polyhole_twisted", "quality_settings_precision#polyhole-twist");
        optgroup->append_single_option_line("hole_to_polyhole_max_edges", "quality_settings_precision#maximum-polyhole-edge-count");

        optgroup = page->new_optgroup(L("Ironing"), L"param_ironing");
        optgroup->append_single_option_line("ironing_type", "quality_settings_ironing#type");
        optgroup->append_single_option_line("ironing_pattern", "quality_settings_ironing#pattern");
        optgroup->append_single_option_line("ironing_flow", "quality_settings_ironing#flow");
        optgroup->append_single_option_line("ironing_spacing", "quality_settings_ironing#line-spacing");
        optgroup->append_single_option_line("ironing_inset", "quality_settings_ironing#inset");
        optgroup->append_single_option_line("ironing_angle", "quality_settings_ironing#angle-offset");
        optgroup->append_single_option_line("ironing_angle_fixed", "quality_settings_ironing#fixed-angle");

        optgroup = page->new_optgroup(L("Z contouring"), L"param_z_contouring");
        optgroup->append_single_option_line("zaa_enabled", "quality_settings_z_contouring");
        optgroup->append_single_option_line("zaa_minimize_perimeter_height", "quality_settings_z_contouring#minimize-wall-height-angle");
        optgroup->append_single_option_line("zaa_min_z", "quality_settings_z_contouring#minimum-z-height");
        optgroup->append_single_option_line("zaa_dont_alternate_fill_direction", "quality_settings_z_contouring#dont-alternate-fill-direction");
        // Orca: it's not used yet, so hide it in UI for now
        // optgroup->append_single_option_line("ironing_expansion");

        optgroup = page->new_optgroup(L("Non-planar printing"), L"param_advanced");
        optgroup->append_single_option_line("use_nonplanar_layers");
        optgroup->append_single_option_line("nonplanar_layers_angle");
        optgroup->append_single_option_line("nonplanar_layers_height");
        optgroup->append_single_option_line("set_nonplanar_top_surface_direction");
        optgroup->append_single_option_line("nonplanar_top_surface_direction");
        optgroup->append_single_option_line("set_nonplanar_top_surface_flow_ratio");
        optgroup->append_single_option_line("nonplanar_top_surface_flow_ratio");

        optgroup = page->new_optgroup(L("Wall generator"), L"param_wall_generator");
        optgroup->append_single_option_line("wall_generator", "quality_settings_wall_generator");
        optgroup->append_single_option_line("wall_transition_angle", "quality_settings_wall_generator#wall-transitioning-threshold-angle");
        optgroup->append_single_option_line("wall_transition_filter_deviation", "quality_settings_wall_generator#wall-transitioning-filter-margin");
        optgroup->append_single_option_line("wall_transition_length", "quality_settings_wall_generator#wall-transitioning-length");
        optgroup->append_single_option_line("wall_distribution_count", "quality_settings_wall_generator#wall-distribution-count");
        optgroup->append_single_option_line("initial_layer_min_bead_width", "quality_settings_wall_generator#first-layer-minimum-wall-width");
        optgroup->append_single_option_line("min_bead_width", "quality_settings_wall_generator#minimum-wall-width");
        optgroup->append_single_option_line("min_feature_size", "quality_settings_wall_generator#minimum-feature-size");
        optgroup->append_single_option_line("min_length_factor", "quality_settings_wall_generator#minimum-wall-length");
        optgroup->append_single_option_line("wall_maximum_resolution", "quality_settings_wall_generator#maximum-wall-resolution");
        optgroup->append_single_option_line("wall_maximum_deviation", "quality_settings_wall_generator#maximum-wall-deviation");

        optgroup = page->new_optgroup(L("Walls and surfaces"), L"param_wall_surface");
        optgroup->append_single_option_line("wall_sequence", "quality_settings_wall_and_surfaces#walls-printing-order");
        optgroup->append_single_option_line("is_infill_first", "quality_settings_wall_and_surfaces#print-infill-first");
        optgroup->append_single_option_line("wall_direction", "quality_settings_wall_and_surfaces#wall-loop-direction");
        optgroup->append_single_option_line("print_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("top_solid_infill_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio", 0);
        optgroup->append_single_option_line("bottom_solid_infill_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("set_other_flow_ratios", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("first_layer_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("outer_wall_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("inner_wall_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("overhang_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("sparse_infill_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("internal_solid_infill_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("gap_fill_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("support_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("support_interface_flow_ratio", "quality_settings_wall_and_surfaces#surface-flow-ratio");
        optgroup->append_single_option_line("only_one_wall_first_layer", "quality_settings_wall_and_surfaces#only-one-wall");
        optgroup->append_single_option_line("only_one_wall_top", "quality_settings_wall_and_surfaces#only-one-wall");
        optgroup->append_single_option_line("min_width_top_surface", "quality_settings_wall_and_surfaces#threshold");
        optgroup->append_single_option_line("reduce_crossing_wall", "quality_settings_wall_and_surfaces#avoid-crossing-walls");
        optgroup->append_single_option_line("max_travel_detour_distance", "quality_settings_wall_and_surfaces#max-detour-length");

        optgroup->append_single_option_line("small_area_infill_flow_compensation", "quality_settings_wall_and_surfaces#small-area-flow-compensation");
        Option option = optgroup->get_option("small_area_infill_flow_compensation_model");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = 15;
        optgroup->append_single_option_line(option, "quality_settings_wall_and_surfaces#small-area-flow-compensation");

        optgroup = page->new_optgroup(L("Bridging"), L"param_bridge");
        optgroup->append_single_option_line("bridge_flow", "quality_settings_bridging#flow-ratio");
        optgroup->append_single_option_line("internal_bridge_flow", "quality_settings_bridging#flow-ratio");
        optgroup->append_single_option_line("bridge_density", "quality_settings_bridging#bridge-density");
        optgroup->append_single_option_line("internal_bridge_density", "quality_settings_bridging#bridge-density");
        optgroup->append_single_option_line("thick_bridges", "quality_settings_bridging#thick-bridges");
        optgroup->append_single_option_line("thick_internal_bridges", "quality_settings_bridging#thick-bridges");
        optgroup->append_single_option_line("enable_extra_bridge_layer", "quality_settings_bridging#extra-bridge-layers");
        optgroup->append_single_option_line("dont_filter_internal_bridges", "quality_settings_bridging#filter-out-small-internal-bridges");
        optgroup->append_single_option_line("counterbore_hole_bridging", "quality_settings_bridging#bridge-counterbore-hole");

        optgroup = page->new_optgroup(L("Overhangs"), L"param_overhang");
        optgroup->append_single_option_line("detect_overhang_wall", "quality_settings_overhangs#detect-overhang-wall");
        optgroup->append_single_option_line("unsupported_wall_last", "quality_settings_overhangs#unsupported-wall-last");
        optgroup->append_single_option_line("make_overhang_printable", "quality_settings_overhangs#make-overhang-printable");
        optgroup->append_single_option_line("make_overhang_printable_angle", "quality_settings_overhangs#maximum-angle");
        optgroup->append_single_option_line("make_overhang_printable_hole_size", "quality_settings_overhangs#hole-area");
        optgroup->append_single_option_line("extra_perimeters_on_overhangs", "quality_settings_overhangs#extra-perimeters-on-overhangs");
        optgroup->append_single_option_line("overhang_reverse", "quality_settings_overhangs#reverse-on-even");
        optgroup->append_single_option_line("overhang_reverse_internal_only", "quality_settings_overhangs#reverse-internal-only");
        optgroup->append_single_option_line("overhang_reverse_threshold", "quality_settings_overhangs#reverse-threshold");

    page = add_options_page(L("Strength"), "custom-gcode_strength"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Walls"), L"param_wall");
        optgroup->append_single_option_line("wall_loops", "strength_settings_walls#wall-loops");
        optgroup->append_single_option_line("alternate_extra_wall", "strength_settings_walls#alternate-extra-wall");
        optgroup->append_single_option_line("detect_thin_wall", "strength_settings_walls#detect-thin-wall");

        optgroup = page->new_optgroup(L("Top/bottom shells"), L"param_shell");

        optgroup->append_single_option_line("top_shell_layers", "strength_settings_top_bottom_shells#shell-layers");
        optgroup->append_single_option_line("top_shell_thickness", "strength_settings_top_bottom_shells#shell-thickness");
        optgroup->append_single_option_line("top_color_penetration_layers", "strength_settings_top_bottom_shells#paint-penetration-layers");
        optgroup->append_single_option_line("top_surface_density", "strength_settings_top_bottom_shells#surface-density");
        optgroup->append_single_option_line("top_surface_pattern", "strength_settings_top_bottom_shells#surface-pattern");
        optgroup->append_single_option_line("top_surface_fill_order", "strength_settings_top_bottom_shells#fill-order");
        optgroup->append_single_option_line("top_layer_direction", "strength_settings_infill#top-bottom-direction");
        optgroup->append_single_option_line("top_surface_expansion", "strength_settings_top_bottom_shells#surface-expansion");
        optgroup->append_single_option_line("top_surface_expansion_margin", "strength_settings_top_bottom_shells#surface-expansion-margin");
        optgroup->append_single_option_line("top_surface_expansion_direction", "strength_settings_top_bottom_shells#surface-expansion-direction");
        optgroup->append_single_option_line("bottom_shell_layers", "strength_settings_top_bottom_shells#shell-layers");
        optgroup->append_single_option_line("bottom_shell_thickness", "strength_settings_top_bottom_shells#shell-thickness");
        optgroup->append_single_option_line("bottom_color_penetration_layers", "strength_settings_top_bottom_shells#paint-penetration-layers");
        optgroup->append_single_option_line("bottom_surface_density", "strength_settings_top_bottom_shells#surface-density");
        optgroup->append_single_option_line("bottom_surface_pattern", "strength_settings_top_bottom_shells#surface-pattern");
        optgroup->append_single_option_line("bottom_surface_fill_order", "strength_settings_top_bottom_shells#fill-order");
        optgroup->append_single_option_line("bottom_layer_direction", "strength_settings_infill#top-bottom-direction");
        optgroup->append_single_option_line("center_of_surface_pattern", "strength_settings_top_bottom_shells#center-surface-pattern-on");
        optgroup->append_single_option_line("top_bottom_infill_wall_overlap", "strength_settings_top_bottom_shells#infillwall-overlap");

        optgroup = page->new_optgroup(L("Infill"), L"param_infill");
        optgroup->append_single_option_line("sparse_infill_density", "strength_settings_infill#sparse-infill-density");
        optgroup->append_single_option_line("fill_multiline", "strength_settings_infill#fill-multiline");
        optgroup->append_single_option_line("sparse_infill_pattern", "strength_settings_infill#sparse-infill-pattern");
        optgroup->append_single_option_line("sparse_infill_strategy", "strength_settings_infill#strategy");
        optgroup->append_single_option_line("adaptive_infill_mode", "strength_settings_patterns#adaptive-density");
        optgroup->append_single_option_line("adaptive_infill_interior_density", "strength_settings_patterns#interior-density");
        optgroup->append_single_option_line("adaptive_infill_gradient", "strength_settings_patterns#adaptive-gradient");
        optgroup->append_single_option_line("gyroid_optimized", "strength_settings_patterns#gyroid-optimized");
        optgroup->append_single_option_line("sparse_infill_smooth_factor", "strength_settings_infill#sparse-infill-smooth-factor");
        optgroup->append_single_option_line("infill_direction", "strength_settings_infill#direction");
        optgroup->append_single_option_line("sparse_infill_rotate_template", "strength_settings_infill_rotation_template_metalanguage");
        optgroup->append_single_option_line("skin_infill_density", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("skeleton_infill_density", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("infill_lock_depth", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("skin_infill_depth", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("skin_infill_line_width", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("skeleton_infill_line_width", "strength_settings_patterns#locked-zag");
        optgroup->append_single_option_line("symmetric_infill_y_axis", "strength_settings_infill#symmetric-infill-y-axis");
        optgroup->append_single_option_line("infill_complete_top", "strength_settings_patterns#fill-pattern-tops");
        optgroup->append_single_option_line("infill_shift_step", "strength_settings_patterns#cross-zag");
        optgroup->append_single_option_line("lateral_lattice_angle_1", "strength_settings_patterns#lateral-lattice");
        optgroup->append_single_option_line("lateral_lattice_angle_2", "strength_settings_patterns#lateral-lattice");
        optgroup->append_single_option_line("infill_overhang_angle", "strength_settings_patterns#lateral-honeycomb");
        optgroup->append_single_option_line("lightning_overhang_angle", "strength_settings_patterns#lightning");
        optgroup->append_single_option_line("lightning_prune_angle", "strength_settings_patterns#lightning");
        optgroup->append_single_option_line("lightning_straightening_angle", "strength_settings_patterns#lightning");
        optgroup->append_single_option_line("infill_anchor_max", "strength_settings_infill#anchor");
        optgroup->append_single_option_line("infill_anchor", "strength_settings_infill#anchor");
        optgroup->append_single_option_line("internal_solid_infill_pattern", "strength_settings_infill#internal-solid-infill");
        optgroup->append_single_option_line("solid_infill_direction", "strength_settings_infill#direction");
        optgroup->append_single_option_line("solid_infill_rotate_template", "strength_settings_infill_rotation_template_metalanguage");
        optgroup->append_single_option_line("gap_fill_target", "strength_settings_infill#apply-gap-fill");
        optgroup->append_single_option_line("filter_out_gap_fill", "strength_settings_infill#filter-out-tiny-gaps");
        optgroup->append_single_option_line("separated_infills", "strength_settings_infill#separated-infills");
        optgroup->append_single_option_line("infill_wall_overlap", "strength_settings_infill#infill-wall-overlap");

        optgroup = page->new_optgroup(L("Advanced"), L"param_advanced");
        optgroup->append_single_option_line("align_infill_direction_to_model", "strength_settings_advanced#align-directions-to-model");
        optgroup->append_single_option_line("extra_solid_infills", "strength_settings_infill#extra-solid-infill");
        optgroup->append_single_option_line("bridge_angle", "strength_settings_advanced#bridge-infill-direction");
        optgroup->append_single_option_line("internal_bridge_angle", "strength_settings_advanced#bridge-infill-direction"); // ORCA: Internal bridge angle override
        optgroup->append_single_option_line("relative_bridge_angle", "strength_settings_advanced#relative-bridge-angle");
        optgroup->append_single_option_line("minimum_sparse_infill_area", "strength_settings_advanced#minimum-sparse-infill-threshold");
        optgroup->append_single_option_line("infill_combination", "strength_settings_advanced#infill-combination");
        optgroup->append_single_option_line("infill_combination_max_layer_height", "strength_settings_advanced#max-layer-height");
        optgroup->append_single_option_line("detect_narrow_internal_solid_infill", "strength_settings_advanced#detect-narrow-internal-solid-infill");
        optgroup->append_single_option_line("ensure_vertical_shell_thickness", "strength_settings_advanced#ensure-vertical-shell-thickness");

    page = add_options_page(L("Speed"), "custom-gcode_speed"); // ORCA: icon only visible on placeholders
        // Orca: each speed below is followed by its volumetric alternative; ConfigManipulation shows one of the two.
        optgroup = page->new_optgroup(L("Speed definition"), L"param_volumetric_speed", 15);
        optgroup->append_single_option_line("enable_volumetric_speeds", "speed_settings_other_layers_speed#volumetric-speeds");
        optgroup = page->new_optgroup(L("First layer speed"), L"param_speed_first", 15);
        optgroup->append_single_option_line("initial_layer_speed", "speed_settings_initial_layer_speed#initial-layer", 0);
        optgroup->append_single_option_line("initial_layer_volumetric_flow", "speed_settings_initial_layer_speed#initial-layer", 0);
        optgroup->append_single_option_line("initial_layer_infill_speed", "speed_settings_initial_layer_speed#initial-layer-infill", 0);
        optgroup->append_single_option_line("initial_layer_infill_volumetric_flow", "speed_settings_initial_layer_speed#initial-layer-infill", 0);
        optgroup->append_single_option_line("initial_layer_travel_speed", "speed_settings_initial_layer_speed#initial-layer-travel-speed", 0);
        optgroup->append_single_option_line("slow_down_layers", "speed_settings_initial_layer_speed#number-of-slow-layers");
        optgroup = page->new_optgroup(L("Other layers speed"), L"param_speed", 15);
        optgroup->append_single_option_line("outer_wall_speed", "speed_settings_other_layers_speed#outer-wall", 0);
        optgroup->append_single_option_line("outer_wall_volumetric_flow", "speed_settings_other_layers_speed#outer-wall", 0);
        optgroup->append_single_option_line("inner_wall_speed", "speed_settings_other_layers_speed#inner-wall", 0);
        optgroup->append_single_option_line("inner_wall_volumetric_flow", "speed_settings_other_layers_speed#inner-wall", 0);
        optgroup->append_single_option_line("small_perimeter_speed", "speed_settings_other_layers_speed#small-perimeters", 0);
        optgroup->append_single_option_line("small_perimeter_threshold", "speed_settings_other_layers_speed#small-perimeters-threshold", 0);
        optgroup->append_single_option_line("sparse_infill_speed", "speed_settings_other_layers_speed#sparse-infill", 0);
        optgroup->append_single_option_line("sparse_infill_volumetric_flow", "speed_settings_other_layers_speed#sparse-infill", 0);
        optgroup->append_single_option_line("internal_solid_infill_speed", "speed_settings_other_layers_speed#internal-solid-infill", 0);
        optgroup->append_single_option_line("internal_solid_infill_volumetric_flow", "speed_settings_other_layers_speed#internal-solid-infill", 0);
        optgroup->append_single_option_line("top_surface_speed", "speed_settings_other_layers_speed#top-surface", 0);
        optgroup->append_single_option_line("top_surface_volumetric_flow", "speed_settings_other_layers_speed#top-surface", 0);
        optgroup->append_single_option_line("gap_infill_speed", "speed_settings_other_layers_speed#gap-infill", 0);
        optgroup->append_single_option_line("gap_infill_volumetric_flow", "speed_settings_other_layers_speed#gap-infill", 0);
        optgroup->append_single_option_line("ironing_speed", "speed_settings_other_layers_speed#ironing-speed");
        optgroup->append_single_option_line("support_speed", "speed_settings_other_layers_speed#support", 0);
        optgroup->append_single_option_line("support_volumetric_flow", "speed_settings_other_layers_speed#support", 0);
        optgroup->append_single_option_line("support_interface_speed", "speed_settings_other_layers_speed#support-interface", 0);
        optgroup->append_single_option_line("support_interface_volumetric_flow", "speed_settings_other_layers_speed#support-interface", 0);
        optgroup->append_single_option_line("small_support_perimeter_speed", "speed_settings_other_layers_speed#small-tree-support-perimeters", 0);
        optgroup->append_single_option_line("small_support_perimeter_threshold", "speed_settings_other_layers_speed#small-tree-support-perimeters-threshold", 0);
        optgroup = page->new_optgroup(L("Overhang speed"), L"param_overhang_speed", 15);
        optgroup->append_single_option_line("enable_overhang_speed", "speed_settings_overhang_speed#slow-down-for-overhang", 0);

        optgroup->append_single_option_line("slowdown_for_curled_perimeters", "speed_settings_overhang_speed#slow-down-for-curled-perimeters", 0);
        Line line = { L("Overhang speed"), optgroup->get_option("overhang_1_4_speed", 0).opt.tooltip };
        line.label_path = "speed_settings_overhang_speed#speed";
        line.append_option(optgroup->get_option("overhang_1_4_speed", 0));
        line.append_option(optgroup->get_option("overhang_2_4_speed", 0));
        line.append_option(optgroup->get_option("overhang_3_4_speed", 0));
        line.append_option(optgroup->get_option("overhang_4_4_speed", 0));
        optgroup->append_line(line);
        optgroup->append_separator();
        line = { L("Bridge"), L("Set speed for external and internal bridges") };
        line.label_path = "speed_settings_overhang_speed#bridge-speed";
        line.append_option(optgroup->get_option("bridge_speed", 0));
        line.append_option(optgroup->get_option("internal_bridge_speed", 0));
        optgroup->append_line(line);
        line = { L("Bridge"), L("Set volumetric speed for external and internal bridges") };
        line.label_path = "speed_settings_overhang_speed#bridge-speed";
        line.append_option(optgroup->get_option("bridge_volumetric_flow", 0));
        line.append_option(optgroup->get_option("internal_bridge_volumetric_flow", 0));
        optgroup->append_line(line);

        optgroup = page->new_optgroup(L("Travel speed"), L"param_travel_speed", 15);
        optgroup->append_single_option_line("travel_speed", "speed_settings_travel", 0);

        optgroup = page->new_optgroup(L("Acceleration"), L"param_acceleration", 15);
        optgroup->append_single_option_line("default_acceleration", "speed_settings_acceleration#normal-printing", 0);
        optgroup->append_single_option_line("outer_wall_acceleration", "speed_settings_acceleration#outer-wall", 0);
        optgroup->append_single_option_line("inner_wall_acceleration", "speed_settings_acceleration#inner-wall", 0);
        optgroup->append_single_option_line("bridge_acceleration", "speed_settings_acceleration#bridge", 0);
        optgroup->append_single_option_line("sparse_infill_acceleration", "speed_settings_acceleration#sparse-infill", 0);
        optgroup->append_single_option_line("internal_solid_infill_acceleration", "speed_settings_acceleration#internal-solid-infill", 0);
        optgroup->append_single_option_line("initial_layer_acceleration", "speed_settings_acceleration#initial-layer", 0);
        optgroup->append_single_option_line("initial_layer_travel_acceleration", "speed_settings_acceleration#initial-layer-travel", 0);
        optgroup->append_single_option_line("top_surface_acceleration", "speed_settings_acceleration#top-surface", 0);
        optgroup->append_single_option_line("travel_acceleration", "speed_settings_acceleration#travel", 0);
        optgroup->append_single_option_line("accel_to_decel_enable", "speed_settings_acceleration#enable-accel-to-decel");
        optgroup->append_single_option_line("accel_to_decel_factor", "speed_settings_acceleration#accel-to-decel");

        optgroup = page->new_optgroup(L("Junction Deviation"), L"param_junction_deviation", 15);
        optgroup->append_single_option_line("default_junction_deviation", "speed_settings_jerk_xy#junction-deviation", 0);

        optgroup = page->new_optgroup(L("Jerk(XY)"), L"param_jerk", 15);
        optgroup->append_single_option_line("default_jerk", "speed_settings_jerk_xy#default", 0);
        optgroup->append_single_option_line("outer_wall_jerk", "speed_settings_jerk_xy#outer-wall", 0);
        optgroup->append_single_option_line("inner_wall_jerk", "speed_settings_jerk_xy#inner-wall", 0);
        optgroup->append_single_option_line("infill_jerk", "speed_settings_jerk_xy#infill", 0);
        optgroup->append_single_option_line("top_surface_jerk", "speed_settings_jerk_xy#top-surface", 0);
        optgroup->append_single_option_line("initial_layer_jerk", "speed_settings_jerk_xy#initial-layer", 0);
        optgroup->append_single_option_line("initial_layer_travel_jerk", "speed_settings_jerk_xy#initial-layer-travel", 0);
        optgroup->append_single_option_line("travel_jerk", "speed_settings_jerk_xy#travel", 0);

        optgroup = page->new_optgroup(L("Advanced"), L"param_advanced", 15);
        optgroup->append_single_option_line("max_volumetric_extrusion_rate_slope", "speed_settings_advanced");
        optgroup->append_single_option_line("max_volumetric_extrusion_rate_slope_segment_length", "speed_settings_advanced");
        optgroup->append_single_option_line("extrusion_rate_smoothing_external_perimeter_only", "speed_settings_advanced#apply-only-on-external-features");

    page = add_options_page(L("Support"), "custom-gcode_support"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Support"), L"param_support");
        optgroup->append_single_option_line("enable_support", "support_settings_support");
        optgroup->append_single_option_line("support_type", "support_settings_support#type");
        optgroup->append_single_option_line("support_style", "support_settings_support#style");
        optgroup->append_single_option_line("support_threshold_angle", "support_settings_support#threshold-angle");
        optgroup->append_single_option_line("support_threshold_overlap", "support_settings_support#threshold-overlap");
        optgroup->append_single_option_line("raft_first_layer_density", "support_settings_support#initial-layer-density");
        optgroup->append_single_option_line("raft_first_layer_expansion", "support_settings_support#initial-layer-expansion");
        optgroup->append_single_option_line("support_on_build_plate_only", "support_settings_support#on-build-plate-only");
        optgroup->append_single_option_line("support_critical_regions_only", "support_settings_support#support-critical-regions-only");
        optgroup->append_single_option_line("support_remove_small_overhang", "support_settings_support#ignore-small-overhangs");
        //optgroup->append_single_option_line("enforce_support_layers", "support_settings_support");

        optgroup = page->new_optgroup(L("Raft"), L"param_raft");
        optgroup->append_single_option_line("raft_layers", "support_settings_raft");
        optgroup->append_single_option_line("raft_contact_distance", "support_settings_raft");
        optgroup->append_single_option_line("raft_expansion", "support_settings_raft");

        optgroup = page->new_optgroup(L("Filament for Supports"), L"param_support_filament");
        optgroup->append_single_option_line("support_filament", "support_settings_filament#base");
        optgroup->append_single_option_line("support_interface_filament", "support_settings_filament#interface");
        optgroup->append_single_option_line("support_interface_not_for_body", "support_settings_filament#avoid-interface-filament-for-base");

        optgroup = page->new_optgroup(L("Support ironing"), L"param_ironing");
        optgroup->append_single_option_line("support_ironing", "support_settings_ironing");
        optgroup->append_single_option_line("support_ironing_pattern", "support_settings_ironing#pattern");
        optgroup->append_single_option_line("support_ironing_flow", "support_settings_ironing#flow");
        optgroup->append_single_option_line("support_ironing_spacing", "support_settings_ironing#line-spacing");

        //optgroup = page->new_optgroup(L("Options for support material and raft"));

        // Support
        optgroup = page->new_optgroup(L("Advanced"), L"param_advanced");
        optgroup->append_single_option_line("support_top_z_distance", "support_settings_advanced#z-distance");
        optgroup->append_single_option_line("support_bottom_z_distance", "support_settings_advanced#z-distance");
        optgroup->append_single_option_line("tree_support_wall_count", "support_settings_advanced#support-wall-loops");
        optgroup->append_single_option_line("support_base_pattern", "support_settings_advanced#base-pattern");
        optgroup->append_single_option_line("support_base_pattern_spacing", "support_settings_advanced#base-pattern-spacing");
        optgroup->append_single_option_line("support_angle", "support_settings_advanced#pattern-angle");
        optgroup->append_single_option_line("support_interface_top_layers", "support_settings_advanced#interface-layers");
        optgroup->append_single_option_line("support_interface_bottom_layers", "support_settings_advanced#interface-layers");
        optgroup->append_single_option_line("support_interface_pattern", "support_settings_advanced#interface-pattern");
        optgroup->append_single_option_line("support_interface_spacing", "support_settings_advanced#interface-spacing");
        optgroup->append_single_option_line("support_bottom_interface_spacing", "support_settings_advanced#interface-spacing");
        optgroup->append_single_option_line("support_expansion", "support_settings_advanced#normal-support-expansion");
        //optgroup->append_single_option_line("support_interface_loop_pattern", "support_settings_advanced");

        optgroup->append_single_option_line("support_object_xy_distance", "support_settings_advanced#supportobject-xy-distance");
        optgroup->append_single_option_line("support_object_first_layer_gap", "support_settings_advanced#supportobject-first-layer-gap");
        optgroup->append_single_option_line("bridge_no_support", "support_settings_advanced#dont-support-bridges");
        optgroup->append_single_option_line("max_bridge_length", "support_settings_advanced#max-bridge-length");
        optgroup->append_single_option_line("independent_support_layer_height", "support_settings_advanced#independent-support-layer-height");

        optgroup = page->new_optgroup(L("Tree supports"), L"param_support_tree");
        optgroup->append_single_option_line("tree_support_tip_diameter", "support_settings_tree#tip-diameter");
        optgroup->append_single_option_line("tree_support_branch_distance", "support_settings_tree#branch-distance");
        optgroup->append_single_option_line("tree_support_branch_distance_organic", "support_settings_tree#branch-distance");
        optgroup->append_single_option_line("tree_support_top_rate", "support_settings_tree#branch-density");
        optgroup->append_single_option_line("tree_support_branch_diameter", "support_settings_tree#branch-diameter");
        optgroup->append_single_option_line("tree_support_branch_diameter_organic", "support_settings_tree#branch-diameter");
        optgroup->append_single_option_line("tree_support_branch_diameter_angle", "support_settings_tree#branch-diameter-angle");
        optgroup->append_single_option_line("tree_support_branch_angle", "support_settings_tree#branch-angle");
        optgroup->append_single_option_line("tree_support_branch_angle_organic", "support_settings_tree#branch-angle");
        optgroup->append_single_option_line("tree_support_angle_slow", "support_settings_tree#preferred-branch-angle");
        optgroup->append_single_option_line("tree_support_auto_brim", "support_settings_tree#auto-brim-width");
        optgroup->append_single_option_line("tree_support_brim_width", "support_settings_tree#tree-support-brim-width");

    page = add_options_page(L("Multimaterial"), "custom-gcode_multi_material"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Prime tower"), L"param_tower");
        optgroup->append_single_option_line("enable_prime_tower", "multimaterial_settings_prime_tower");
        optgroup->append_single_option_line("prime_tower_skip_points", "multimaterial_settings_prime_tower#skip-points");
        optgroup->append_single_option_line("enable_tower_interface_features", "multimaterial_settings_prime_tower#enable-tower-interface-features");
        optgroup->append_single_option_line("enable_tower_interface_cooldown_during_tower", "multimaterial_settings_prime_tower#cool-down-from-interface-boost-during-prime-tower");
        optgroup->append_single_option_line("prime_tower_enable_framework", "multimaterial_settings_prime_tower#internal-ribs");
        optgroup->append_single_option_line("prime_tower_width", "multimaterial_settings_prime_tower#width");
        optgroup->append_single_option_line("belt_purge_tower_width", "multimaterial_settings_prime_tower#belt-purge-tower-width");
        optgroup->append_single_option_line("prime_volume", "multimaterial_settings_prime_tower#prime-volume");
        optgroup->append_single_option_line("prime_tower_brim_width", "multimaterial_settings_prime_tower#brim-width");
        optgroup->append_single_option_line("prime_tower_infill_gap", "multimaterial_settings_prime_tower#infill-gap");
        optgroup->append_single_option_line("wipe_tower_rotation_angle", "multimaterial_settings_prime_tower#wipe-tower-rotation-angle");
        optgroup->append_single_option_line("wipe_tower_bridging", "multimaterial_settings_prime_tower#maximal-bridging-distance");
        optgroup->append_single_option_line("wipe_tower_extra_spacing", "multimaterial_settings_prime_tower#wipe-tower-purge-lines-spacing");
        optgroup->append_single_option_line("wipe_tower_extra_flow", "multimaterial_settings_prime_tower#extra-flow-for-purge");
        optgroup->append_single_option_line("wipe_tower_max_purge_speed", "multimaterial_settings_prime_tower#maximum-wipe-tower-print-speed");
        optgroup->append_single_option_line("wipe_tower_wall_type", "multimaterial_settings_prime_tower#wall-type");
        optgroup->append_single_option_line("wipe_tower_cone_angle", "multimaterial_settings_prime_tower#stabilization-cone-apex-angle");
        optgroup->append_single_option_line("wipe_tower_extra_rib_length", "multimaterial_settings_prime_tower#extra-rib-length");
        optgroup->append_single_option_line("wipe_tower_rib_width", "multimaterial_settings_prime_tower#rib-width");
        optgroup->append_single_option_line("wipe_tower_fillet_wall", "multimaterial_settings_prime_tower#fillet-wall");
        optgroup->append_single_option_line("wipe_tower_no_sparse_layers", "multimaterial_settings_prime_tower#no-sparse-layers");
        optgroup->append_single_option_line("wipe_tower_sparse_layers_combination", "multimaterial_settings_prime_tower#combine-sparse-layers");
        optgroup->append_single_option_line("single_extruder_multi_material_priming", "multimaterial_settings_prime_tower#prime-all-printing-extruders");

        optgroup = page->new_optgroup(L("Filament for Features"), L"param_filament_for_features");
        optgroup->append_single_option_line("outer_wall_filament_id", "multimaterial_settings_filament_for_features#outer-walls");
        optgroup->append_single_option_line("inner_wall_filament_id", "multimaterial_settings_filament_for_features#inner-walls");
        optgroup->append_single_option_line("sparse_infill_filament_id", "multimaterial_settings_filament_for_features#sparse-infill");
        optgroup->append_single_option_line("internal_solid_filament_id", "multimaterial_settings_filament_for_features#internal-solid-infill");
        optgroup->append_single_option_line("top_surface_filament_id", "multimaterial_settings_filament_for_features#top-surface");
        optgroup->append_single_option_line("bottom_surface_filament_id", "multimaterial_settings_filament_for_features#bottom-surface");
        optgroup->append_single_option_line("brim_filament_id", "multimaterial_settings_filament_for_features#brim");
        optgroup->append_single_option_line("wipe_tower_filament", "multimaterial_settings_filament_for_features#wipe-tower");

        optgroup = page->new_optgroup(L("Ooze prevention"), L"param_ooze_prevention");
        optgroup->append_single_option_line("ooze_prevention", "multimaterial_settings_ooze_prevention");
        optgroup->append_single_option_line("standby_temperature_delta", "multimaterial_settings_ooze_prevention#temperature-variation");
        optgroup->append_single_option_line("preheat_time", "multimaterial_settings_ooze_prevention#preheat-time");
        optgroup->append_single_option_line("preheat_steps", "multimaterial_settings_ooze_prevention#preheat-steps");

        optgroup = page->new_optgroup(L("Flush options"), L"param_flush");
        optgroup->append_single_option_line("flush_into_infill", "multimaterial_settings_flush_options#flush-into-objects-infill");
        optgroup->append_single_option_line("flush_into_objects", "multimaterial_settings_flush_options#flush-into-this-object");
        optgroup->append_single_option_line("flush_into_support", "multimaterial_settings_flush_options#flush-into-objects-support");
        optgroup = page->new_optgroup(L("Advanced"), L"advanced");
        optgroup->append_single_option_line("interlocking_beam", "multimaterial_settings_advanced#interlocking-beam");
        optgroup->append_single_option_line("toolchange_ordering", "multimaterial_settings_advanced#toolchange-ordering");
        optgroup->append_single_option_line("toolchange_cyclic_order", "multimaterial_settings_advanced#toolchange-order");
        optgroup->append_single_option_line("toolchange_cyclic_first_layer", "multimaterial_settings_advanced#toolchange-order");
        optgroup->append_single_option_line("interface_shells", "multimaterial_settings_advanced#interface-shells");
        optgroup->append_single_option_line("mmu_segmented_region_max_width", "multimaterial_settings_advanced#maximum-width-of-segmented-region");
        optgroup->append_single_option_line("mmu_segmented_region_interlocking_depth", "multimaterial_settings_advanced#interlocking-depth-of-segmented-region");
        optgroup->append_single_option_line("interlocking_beam_width", "multimaterial_settings_advanced#interlocking-beam-width");
        optgroup->append_single_option_line("interlocking_orientation", "multimaterial_settings_advanced#interlocking-direction");
        optgroup->append_single_option_line("interlocking_beam_layer_count", "multimaterial_settings_advanced#interlocking-beam-layers");
        optgroup->append_single_option_line("interlocking_depth", "multimaterial_settings_advanced#interlocking-depth");
        optgroup->append_single_option_line("interlocking_boundary_avoidance", "multimaterial_settings_advanced#interlocking-boundary-avoidance");

    page = add_options_page(L("Others"), "custom-gcode_other"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Skirt"), L"param_skirt");
        optgroup->append_single_option_line("skirt_loops", "others_settings_skirt#loops");
        optgroup->append_single_option_line("skirt_type", "others_settings_skirt#type");
        optgroup->append_single_option_line("min_skirt_length", "others_settings_skirt#minimum-extrusion-length");
        optgroup->append_single_option_line("skirt_distance", "others_settings_skirt#distance");
        optgroup->append_single_option_line("skirt_start_angle", "others_settings_skirt#start-point");
        optgroup->append_single_option_line("skirt_speed", "others_settings_skirt#speed");
        optgroup->append_single_option_line("skirt_height", "others_settings_skirt#height");
        optgroup->append_single_option_line("draft_shield", "others_settings_skirt#shield");
        optgroup->append_single_option_line("single_loop_draft_shield", "others_settings_skirt#single-loop-after-first-layer");

        optgroup = page->new_optgroup(L("Brim"), L"param_adhension");
        optgroup->append_single_option_line("brim_type", "others_settings_brim#type");
        optgroup->append_single_option_line("brim_width", "others_settings_brim#width");
        optgroup->append_single_option_line("leading_brim_length", "others_settings_brim#leading-length");
        optgroup->append_single_option_line("extra_brim_width", "others_settings_brim#extra-width");
        optgroup->append_single_option_line("brim_object_gap", "others_settings_brim#brim-object-gap");
        optgroup->append_single_option_line("brim_flow_ratio", "others_settings_brim#brim-flow-ratio");
        optgroup->append_single_option_line("brim_use_efc_outline", "others_settings_brim#brim-use-efc-outline");
        optgroup->append_single_option_line("combine_brims", "others_settings_brim#combine-brims");
        optgroup->append_single_option_line("brim_ears_max_angle", "others_settings_brim#ear-max-angle");
        optgroup->append_single_option_line("brim_ears_detection_length", "others_settings_brim#ear-detection-radius");
        optgroup->append_single_option_line("brim_ears_outer_only", "others_settings_brim#brim-ears-outer-only");

        optgroup = page->new_optgroup(L("Special mode"), L"param_special");
        optgroup->append_single_option_line("slicing_mode", "others_settings_special_mode#slicing-mode");
        optgroup->append_single_option_line("print_sequence", "others_settings_special_mode#print-sequence");
        optgroup->append_single_option_line("print_order", "others_settings_special_mode#intra-layer-order");
        optgroup->append_single_option_line("spiral_mode", "others_settings_special_mode#spiral-vase");
        optgroup->append_single_option_line("spiral_mode_smooth", "others_settings_special_mode#smooth-spiral");
        optgroup->append_single_option_line("spiral_mode_max_xy_smoothing", "others_settings_special_mode#max-xy-smoothing");
        optgroup->append_single_option_line("spiral_starting_flow_ratio", "others_settings_special_mode#spiral-starting-flow-ratio");
        optgroup->append_single_option_line("spiral_finishing_flow_ratio", "others_settings_special_mode#spiral-finishing-flow-ratio");

        optgroup->append_single_option_line("timelapse_type", "others_settings_special_mode#timelapse");
        optgroup->append_single_option_line("enable_wrapping_detection", "others_settings_special_mode#enable-clumping-detection");

        optgroup = page->new_optgroup(L("Fuzzy skin"), L"fuzzy_skin");
        optgroup->append_single_option_line("fuzzy_skin", "others_settings_fuzzy_skin#fuzzy-skin-mode");
        optgroup->append_single_option_line("fuzzy_skin_mode", "others_settings_fuzzy_skin#fuzzy-skin-generator-mode");
        optgroup->append_single_option_line("fuzzy_skin_noise_type", "others_settings_fuzzy_skin#noise-type");
        optgroup->append_single_option_line("fuzzy_skin_point_distance", "others_settings_fuzzy_skin#point-distance");
        optgroup->append_single_option_line("fuzzy_skin_thickness", "others_settings_fuzzy_skin#skin-thickness");
        optgroup->append_single_option_line("fuzzy_skin_scale", "others_settings_fuzzy_skin#skin-feature-size");
        optgroup->append_single_option_line("fuzzy_skin_octaves", "others_settings_fuzzy_skin#skin-noise-octaves");
        optgroup->append_single_option_line("fuzzy_skin_persistence", "others_settings_fuzzy_skin#skin-noise-persistence");
        optgroup->append_single_option_line("fuzzy_skin_ripples_per_layer", "others_settings_fuzzy_skin#ripples-per-layer");
        optgroup->append_single_option_line("fuzzy_skin_ripple_offset", "others_settings_fuzzy_skin#ripple-offset");
        optgroup->append_single_option_line("fuzzy_skin_layers_between_ripple_offset", "others_settings_fuzzy_skin#layers-between-ripple-offset");
        optgroup->append_single_option_line("fuzzy_skin_first_layer", "others_settings_fuzzy_skin#apply-fuzzy-skin-to-first-layer");

        optgroup = page->new_optgroup(L("G-code output"), L"param_gcode");
        optgroup->append_single_option_line("reduce_infill_retraction", "others_settings_g_code_output#reduce-infill-retraction");
        optgroup->append_single_option_line("gcode_add_line_number", "others_settings_g_code_output#add-line-number");
        optgroup->append_single_option_line("gcode_comments", "others_settings_g_code_output#verbose-g-code");
        optgroup->append_single_option_line("high_precision_gcode", "others_settings_g_code_output#high-precision-g-code");
        optgroup->append_single_option_line("gcode_label_objects", "others_settings_g_code_output#label-objects");
        optgroup->append_single_option_line("exclude_object", "others_settings_g_code_output#exclude-objects");
        optgroup->append_single_option_line("exclude_object_tolerance", "others_settings_g_code_output#outline-tolerance");
        option = optgroup->get_option("filename_format");
        // option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.multiline = true;
        // option.opt.height = 5;
        optgroup->append_single_option_line(option, "others_settings_g_code_output#filename-format");

        optgroup = page->new_optgroup(L("Change extrusion role G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = [this](const t_config_option_key& opt_key) { edit_custom_gcode(opt_key); };
        option = optgroup->get_option("process_change_extrusion_role_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = 15;
        optgroup->append_single_option_line(option, "others_settings_g_code_output#change-extrusion-role-g-code");

        optgroup = page->new_optgroup(L("Post-processing Scripts"), L"param_gcode", 0);
        option = optgroup->get_option("post_process");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = 15;
        optgroup->append_single_option_line(option, "others_settings_post_processing_scripts");

        optgroup = page->new_optgroup(L("Slicing Pipeline Plugin"), L"param_gcode", 0);
        optgroup->hide_labels();
        option = optgroup->get_option("slicing_pipeline_plugin");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "plugins_types#slicing-pipeline");

        // Its own group: the one above hides its labels, and this row needs its label — and the revert
        // arrow beside it — to show. No label-width override either, as a 0 there means "no label column".
        optgroup = page->new_optgroup(L("Plugin Configuration"), L"param_gcode");
        optgroup->append_single_option_line("print_plugin_config_overrides");

        optgroup = page->new_optgroup(L("Notes"), "note", 0);
        option = optgroup->get_option("notes");
        option.opt.full_width = true;
        option.opt.height = 25;//250;
        optgroup->append_single_option_line(option, "others_settings_notes");

    // Orca: hide the dependencies tab for process for now. The UI is not ready yet.
    // page = add_options_page(L("Dependencies"), "param_profile_dependencies"); // icons ready
    //     optgroup = page->new_optgroup(L("Profile dependencies"), "param_profile_dependencies"); // icons ready

    //     create_line_with_widget(optgroup.get(), "compatible_printers", "", [this](wxWindow* parent) {
    //         return compatible_widget_create(parent, m_compatible_printers);
    //     });

    //     option = optgroup->get_option("compatible_printers_condition");
    //     option.opt.full_width = true;
    //     optgroup->append_single_option_line(option);

    //     build_preset_description_line(optgroup.get());
}

// Reload current config (aka presets->edited_preset->config) into the UI fields.
void TabPrint::reload_config()
{
    this->compatible_widget_reload(m_compatible_printers);
    Tab::reload_config();
}

void TabPrint::update_description_lines()
{
    Tab::update_description_lines();

    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptSLA)
        return;

    if (m_active_page && m_active_page->title() == "Layers and perimeters" &&
        m_recommended_thin_wall_thickness_description_line && m_top_bottom_shell_thickness_explanation)
    {
        m_recommended_thin_wall_thickness_description_line->SetText(
            from_u8(PresetHints::recommended_thin_wall_thickness(*m_preset_bundle)));
        m_top_bottom_shell_thickness_explanation->SetText(
            from_u8(PresetHints::top_bottom_shell_thickness_explanation(*m_preset_bundle)));
    }

}

void TabPrint::toggle_options()
{
    if (!m_active_page) return;
    // BBS: whether the preset is Bambu Lab printer
    if (m_preset_bundle) {
        bool is_BBL_printer = wxGetApp().preset_bundle->is_bbl_vendor();
        m_config_manipulation.set_is_BBL_Printer(is_BBL_printer);
    }

    m_config_manipulation.toggle_print_fff_options(m_config, int(intptr_t(m_extruder_switch->GetClientData())), m_type < Preset::TYPE_COUNT);

    if (m_type == Preset::TYPE_PLATE) {
        const auto &printer_config = m_preset_bundle->printers.get_edited_preset().config;
        toggle_option("curr_bed_type", m_preset_bundle->is_bbl_vendor() || printer_config.opt_bool("support_multi_bed_types"), -1,
            _L("The selected printer does not support multiple bed types."));
    }

    Field *field = m_active_page->get_field("support_style");
    auto   support_type = m_config->opt_enum<SupportType>("support_type");
    if (auto choice = dynamic_cast<Choice*>(field)) {
        auto def = print_config_def.get("support_style");
        std::vector<int> enum_set_normal = {smsDefault, smsGrid, smsSnug };
        std::vector<int> enum_set_tree   = { smsDefault, smsTreeSlim, smsTreeStrong, smsTreeHybrid, smsTreeOrganic };
        auto &           set             = is_tree(support_type) ? enum_set_tree : enum_set_normal;
        auto &           opt             = const_cast<ConfigOptionDef &>(field->m_opt);
        auto             cb              = dynamic_cast<ComboBox *>(choice->window);
        auto             n               = cb->GetValue();
        opt.enum_values.clear();
        opt.enum_labels.clear();
        cb->Clear();
        for (auto i : set) {
            opt.enum_values.push_back(def->enum_values[i]);
            opt.enum_labels.push_back(def->enum_labels[i]);
            cb->Append(_(def->enum_labels[i]));
        }
        cb->SetValue(n);
    }

    // "Leading edge only" describes where a part meets a moving belt, so it is offered only
    // on belt printers.  Same pattern as support_style above: the field owns a copy of the
    // option definition, and Choice maps the combobox selection straight onto that copy's
    // enum_values, so rewriting both together keeps the mapping correct.
    field = m_active_page->get_field("brim_type");
    if (auto choice = dynamic_cast<Choice *>(field)) {
        bool is_belt_printer = false;
        if (m_preset_bundle) {
            const auto *belt_opt = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionBool>("belt_printer");
            if (belt_opt)
                is_belt_printer = belt_opt->value;
        }
        auto        def = print_config_def.get("brim_type");
        const auto  current = m_config->opt_enum<BrimType>("brim_type");
        auto       &opt = const_cast<ConfigOptionDef &>(field->m_opt);
        auto        cb  = dynamic_cast<ComboBox *>(choice->window);
        // Keep the entry if it is already selected, so switching to a non-belt
        // printer cannot leave the control showing a value it does not offer.
        const bool  offer_leading_edge = is_belt_printer || current == btLeadingEdgeOnly;
        const bool  offered = std::find(opt.enum_values.begin(), opt.enum_values.end(), "leading_edge_only") != opt.enum_values.end();
        if (cb != nullptr && offer_leading_edge != offered) {
            auto n = cb->GetValue();
            opt.enum_values.clear();
            opt.enum_labels.clear();
            cb->Clear();
            for (size_t i = 0; i < def->enum_values.size(); ++ i) {
                if (def->enum_values[i] == "leading_edge_only" && ! offer_leading_edge)
                    continue;
                opt.enum_values.push_back(def->enum_values[i]);
                opt.enum_labels.push_back(def->enum_labels[i]);
                cb->Append(_(def->enum_labels[i]));
            }
            cb->SetValue(n);
        }
    }

    // BBL printers do not support cone wipe tower
    field = m_active_page->get_field("wipe_tower_wall_type");
    if (auto choice = dynamic_cast<Choice*>(field)) {
        auto def = print_config_def.get("wipe_tower_wall_type");
        std::vector<int> enum_set_bbl      = {wtwRectangle, wtwRib};
        std::vector<int> enum_set_none_bbl = {wtwRectangle, wtwCone, wtwRib};
        auto&            set               = m_config_manipulation.get_is_BBL_Printer() ? enum_set_bbl : enum_set_none_bbl;
        auto&            opt               = const_cast<ConfigOptionDef&>(field->m_opt);
        auto             cb                = dynamic_cast<ComboBox*>(choice->window);
        auto             n                 = cb->GetValue();
        opt.enum_values.clear();
        opt.enum_labels.clear();
        cb->Clear();
        for (auto i : set) {
            opt.enum_values.push_back(def->enum_values[i]);
            opt.enum_labels.push_back(def->enum_labels[i]);
            cb->Append(_(def->enum_labels[i]));
        }
        cb->SetValue(n);
    }
}

void TabPrint::update()
{
    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptSLA)
        return; // ys_FIXME

    m_update_cnt++;

    // ysFIXME: It's temporary workaround and should be clewer reworked:
    // Note: This workaround works till "enable_support" and "overhangs" is exclusive sets of mutually no-exclusive parameters.
    // But it should be corrected when we will have more such sets.
    // Disable check of the compatibility of the "enable_support" and "overhangs" options for saved user profile
    // NOTE: Initialization of the support_material_overhangs_queried value have to be processed just ones
    if (!m_config_manipulation.is_initialized_support_material_overhangs_queried())
    {
        const Preset& selected_preset = m_preset_bundle->prints.get_selected_preset();
        bool is_user_and_saved_preset = !selected_preset.is_system && !selected_preset.is_dirty;
        bool support_material_overhangs_queried = m_config->opt_bool("enable_support") && !m_config->opt_bool("detect_overhang_wall");
        m_config_manipulation.initialize_support_material_overhangs_queried(is_user_and_saved_preset && support_material_overhangs_queried);
    }

    m_config_manipulation.update_print_fff_config(m_config, m_type < Preset::TYPE_COUNT, m_type == Preset::TYPE_PLATE);

    update_description_lines();
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();

    m_update_cnt--;

    if (m_update_cnt==0) {
        if (m_active_page && !(m_active_page->title() == "Dependencies"))
            toggle_options();
        if (!m_publish_host) {
            // update() could be called during undo/redo execution
            // Update of objectList can cause a crash in this case (because m_objects doesn't match ObjectList)
            // Before the main window is shown no object can be selected, and the refresh would only lay out the sidebar.
            if (m_type != Preset::TYPE_MODEL && !wxGetApp().plater()->inside_snapshot_capture() && wxGetApp().mainframe->IsShown())
                wxGetApp().obj_list()->update_and_show_object_settings_item();

            wxGetApp().mainframe->on_config_changed(m_config);
        }
    }
}

int TabPrint::extruder_variant_index(int extruder_id, NozzleVolumeType nozzle_type)
{
    const auto *extruders = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnumsGeneric>("extruder_type");
    if (extruders == nullptr || extruder_id < 0 || extruder_id >= int(extruders->size()))
        return -1;
    return m_config->get_index_for_extruder(extruder_id + 1, "print_extruder_id", ExtruderType(extruders->values[extruder_id]), nozzle_type,
                                            "print_extruder_variant");
}

void TabPrint::clear_pages()
{
    Tab::clear_pages();

    m_recommended_thin_wall_thickness_description_line = nullptr;
    m_top_bottom_shell_thickness_explanation = nullptr;
}

//BBS: GUI refactor

static std::vector<std::string> intersect(std::vector<std::string> const& l, std::vector<std::string> const& r)
{
    std::vector<std::string> t;
    std::copy_if(r.begin(), r.end(), std::back_inserter(t), [&l](auto & e) { return std::find(l.begin(), l.end(), e) != l.end(); });
    return t;
}

static std::vector<std::string> concat(std::vector<std::string> const& l, std::vector<std::string> const& r)
{
    std::vector<std::string> t;
    bool l_is_sorted = std::is_sorted(l.begin(), l.end());
    bool r_is_sorted = std::is_sorted(r.begin(), r.end());

    if (l_is_sorted && r_is_sorted) {
        std::set_union(l.begin(), l.end(), r.begin(), r.end(), std::back_inserter(t));
        return t;
    }

    std::vector<std::string> l_sorted = l;
    std::vector<std::string> r_sorted = r;
    std::sort(l_sorted.begin(), l_sorted.end());
    std::sort(r_sorted.begin(), r_sorted.end());
    std::set_union(l_sorted.begin(), l_sorted.end(), r_sorted.begin(), r_sorted.end(), std::back_inserter(t));
    return t;
}

static std::vector<std::string> substruct(std::vector<std::string> const& l, std::vector<std::string> const& r)
{
    std::vector<std::string> t;
    std::copy_if(l.begin(), l.end(), std::back_inserter(t), [&r](auto & e) { return std::find(r.begin(), r.end(), e) == r.end(); });
    return t;
}

TabPrintModel::TabPrintModel(ParamsPanel* parent, std::vector<std::string> const & keys)
    : TabPrint(parent, Preset::TYPE_MODEL)
    , m_keys(intersect(Preset::print_options(), keys))
    , m_prints(Preset::TYPE_MODEL, Preset::print_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
{
    m_opt_status_value = osInitValue | osSystemValue;
    m_is_default_preset = true;
}

void TabPrintModel::build()
{
    m_presets = &m_prints;
    TabPrint::build();
    init_options_list();

    auto page = add_options_page(L("Frequent"), "empty");
        auto optgroup = page->new_optgroup("");
            optgroup->append_single_option_line("layer_height", "quality_settings_layer_height");
            optgroup->append_single_option_line("sparse_infill_density", "strength_settings_infill#sparse-infill-density");
            optgroup->append_single_option_line("wall_loops", "strength_settings_walls#wall-loops");
            optgroup->append_single_option_line("enable_support", "support_settings_support");
    m_pages.pop_back();
    m_pages.insert(m_pages.begin(), page);

    for (auto p : m_pages) {
        for (auto g : p->m_optgroups) {
            g->remove_option_if([this](auto &key) { return !has_key(key); });
            g->have_sys_config = [this] { m_back_to_sys = true; return true; };
        }
        p->m_optgroups.erase(std::remove_if(p->m_optgroups.begin(), p->m_optgroups.end(), [](auto & g) {
            return g->get_lines().empty();
        }), p->m_optgroups.end());
    }
    m_pages.erase(std::remove_if(m_pages.begin(), m_pages.end(), [](auto & p) {
        return p->m_optgroups.empty();
    }), m_pages.end());
}

void TabPrintModel::set_model_config(std::map<ObjectBase *, ModelConfig *> const & object_configs)
{
    m_object_configs = object_configs;
    m_prints.get_selected_preset().config.apply(*m_parent_tab->m_config);
    update_model_config();
}

static std::vector<std::string> variant_keys(DynamicPrintConfig const & config)
{
    std::vector<std::string> t;
    for (const std::string &opt_key : config.keys()) {
        auto opt = config.option(opt_key);
        if (opt->type() & coVectorType) {
            auto vec = dynamic_cast<ConfigOptionVectorBase const *>(opt);
            for (size_t i = 0; i < vec->size(); i++)
                if (!vec->is_nil(i))
                    t.push_back(opt_key + "#" + std::to_string(i));
        } else {
            t.push_back(opt_key);
        }
    }
    return t;
}

void TabPrintModel::update_model_config()
{
    if (m_config_manipulation.is_applying()) {
        return;
    }
    m_config->apply(*m_parent_tab->m_config);
    if (m_type != Preset::TYPE_PLATE) {
        m_config->apply_only(*wxGetApp().plate_tab->get_config(), plate_keys);
    }
    m_null_keys.clear();
    if (!m_object_configs.empty()) {
        DynamicPrintConfig const & global_config= *m_config;
        DynamicPrintConfig const & local_config = m_object_configs.begin()->second->get();
        DynamicPrintConfig diff_config;
        std::vector<std::string> all_keys = variant_keys(local_config); // at least one has these keys
        std::vector<std::string> local_diffs; // all diff keys to first config
        if (m_object_configs.size() > 1) {
            std::vector<std::string> global_diffs; // all diff keys to global config
            for (auto & config : m_object_configs) {
                all_keys = concat(all_keys, variant_keys(config.second->get()));
                auto diffs = deep_diff(config.second->get(), global_config, false);
                global_diffs = concat(global_diffs, diffs);
                diff_config.apply_only(config.second->get(), diffs);
                if (&config.second->get() == &local_config) continue;
                local_diffs = concat(local_diffs, deep_diff(local_config, config.second->get()));
            }
            m_null_keys = intersect(global_diffs, local_diffs);
            m_config->apply(diff_config);
        }
        m_all_keys.clear();
        std::copy_if(all_keys.begin(), all_keys.end(), std::back_inserter(m_all_keys), [this](std::string & e) {
            auto iter = std::lower_bound(m_keys.begin(), m_keys.end(), e);
            if (auto n = e.find('#'); n == std::string::npos)
                return iter != m_keys.end() && e == *iter;
            else
                return iter != m_keys.begin() && e.compare(0, n, *--iter) == 0;
        });
        // except those than all equal on
        auto local_keys = substruct(m_all_keys, local_diffs);
        auto iter = std::partition(local_keys.begin(), local_keys.end(), [] (auto & e) {
            return e.find('#') == std::string::npos;
        });
        m_config->apply_only(local_config, std::vector<std::string>(local_keys.begin(), iter));
        for (; iter != local_keys.end(); ++iter) {
            int n = iter->find('#');
            auto opt_key = iter->substr(0, n);
            n = std::atoi(iter->c_str() + n + 1);
            auto vec = dynamic_cast<ConfigOptionVectorBase *>(m_config->option(opt_key));
            vec->set_at(local_config.option(opt_key), n, n);
        }
        m_config_manipulation.apply_null_fff_config(m_config, m_null_keys, m_object_configs);

        if (m_type == Preset::Type::TYPE_PLATE) {
            // Reset m_config manually because there's no corresponding config in m_parent_tab->m_config
            for (auto plate_item : m_object_configs) {
                const DynamicPrintConfig& plate_config = plate_item.second->get();
                BedType plate_bed_type = (BedType)0;
                PrintSequence plate_print_seq = (PrintSequence)0;
                if (!plate_config.has("curr_bed_type")) {
                    // same as global
                    DynamicConfig& global_cfg = m_preset_bundle->project_config;
                    if (global_cfg.has("curr_bed_type")) {
                        BedType global_bed_type = global_cfg.opt_enum<BedType>("curr_bed_type");
                        m_config->set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(global_bed_type));
                    }
                }
                if (!plate_config.has("first_layer_print_sequence")) {
                    m_config->set_key_value("first_layer_sequence_choice", new ConfigOptionEnum<LayerSeq>(flsAuto));
                }
                else {
                    replace(m_all_keys.begin(), m_all_keys.end(), std::string("first_layer_print_sequence"), std::string("first_layer_sequence_choice"));
                    m_config->set_key_value("first_layer_sequence_choice", new ConfigOptionEnum<LayerSeq>(flsCustomize));
                }
                if (!plate_config.has("other_layers_print_sequence")) {
                    m_config->set_key_value("other_layers_sequence_choice", new ConfigOptionEnum<LayerSeq>(flsAuto));
                }
                else {
                    replace(m_all_keys.begin(), m_all_keys.end(), std::string("other_layers_print_sequence"), std::string("other_layers_sequence_choice"));
                    m_config->set_key_value("other_layers_sequence_choice", new ConfigOptionEnum<LayerSeq>(flsCustomize));
                }
                notify_changed(plate_item.first);
            }
        }
    }

    toggle_options();
    if (m_active_page)
        m_active_page->update_visibility(m_mode, true); // for taggle line
    update_dirty();
    TabPrint::reload_config();
    //update();
    if (!m_null_keys.empty()) {
        if (m_active_page) {
            auto null_keys = m_null_keys;
            filter_diff_option(null_keys);
            for (auto k : null_keys) {
                auto f = m_active_page->get_field(k);
                if (f)
                    f->set_value(boost::any(), false);
            }
        }
    }
}

void TabPrintModel::reset_model_config()
{
    if (m_object_configs.empty()) return;
    wxGetApp().plater()->take_snapshot(std::string("Reset Options"));
    for (auto config : m_object_configs) {
        auto rmkeys = intersect(m_keys, config.second->keys());
        for (auto& k : rmkeys) {
            config.second->erase(k);
        }
        notify_changed(config.first);
    }
    update_model_config();
    wxGetApp().mainframe->on_config_changed(m_config);
}

bool TabPrintModel::has_key(std::string const& key)
{
    return std::find(m_keys.begin(), m_keys.end(), key) != m_keys.end();
}

void TabPrintModel::activate_selected_page(std::function<void()> throw_if_canceled)
{
    TabPrint::activate_selected_page(throw_if_canceled);
    if (m_active_page) {
        auto null_keys = m_null_keys;
        filter_diff_option(null_keys);
        for (auto k : null_keys) {
            auto f = m_active_page->get_field(k);
            if (f)
                f->set_value(boost::any(), false);
        }
    }
    if (m_type == Preset::TYPE_PLATE)
        static_cast<TabPrintPlate *>(this)->update_mixed_filament_seq_state();
}

// A mixed-color slot resolves to a different physical filament per layer, so a
// user-defined filament print order cannot be honoured while one exists.
void TabPrintPlate::update_mixed_filament_seq_state()
{
    if (!m_active_page) return;
    auto &proj_cfg  = m_preset_bundle->project_config;
    auto *opt       = proj_cfg.option<ConfigOptionBools>("filament_is_mixed");
    bool  has_mixed = opt && has_any_mixed_filament(opt->values);
    const wxString mixed_filament_order_reason = _L("Custom filament print order is unavailable while the plate contains mixed-color filaments.");

    toggle_option("first_layer_sequence_choice", !has_mixed, -1, mixed_filament_order_reason);
    toggle_option("other_layers_sequence_choice", !has_mixed, -1, mixed_filament_order_reason);
}

void TabPrintModel::on_value_change(const std::string& opt_id, const boost::any& value)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    // TODO: support opt_index, translate by OptionsGroup's m_opt_map
    if (m_config_manipulation.is_applying()) {
        TabPrint::on_value_change(opt_id, value);
        return;
    }
    auto opt_key   = opt_id;
    auto opt_id2   = opt_id;
    int opt_index = -1;
    if (auto n = opt_key.find('#'); n != std::string::npos) {
        opt_key = opt_key.substr(0, n);
        auto iter = m_active_page->m_opt_id_map.lower_bound(opt_key);
        // Without a mapping for this field, its own id carries the index.
        if (iter != m_active_page->m_opt_id_map.end() && iter->second == opt_id)
            opt_id2 = iter->first;
        opt_index = std::atoi(opt_id2.c_str() + n + 1);
    }
    if (!has_key(opt_key))
        return;
    if (!m_object_configs.empty())
        wxGetApp().plater()->take_snapshot((boost::format("Change Option %s") % opt_id2).str());
    auto inull = std::find(m_null_keys.begin(), m_null_keys.end(), opt_id2);
    // always add object config
    bool set   = true; // *m_config->option(k) != *m_prints.get_selected_preset().config.option(k) || inull != m_null_keys.end();
    auto tab_opt = dynamic_cast<ConfigOptionVectorBase *>(m_config->option(opt_key));
    static std::map<ConfigOptionType, ConfigOptionVectorBase const *> null_vecs {
        {coBools, new ConfigOptionBoolsNullable(std::initializer_list<unsigned char>{ConfigOptionBoolsNullable::nil_value()})},
        {coInts, new ConfigOptionIntsNullable(1, ConfigOptionIntsNullable::nil_value())},
        {coFloats, new ConfigOptionFloatsNullable(1, ConfigOptionFloatsNullable::nil_value())},
        {coPercents, new ConfigOptionPercentsNullable(1, ConfigOptionPercentsNullable::nil_value())},
        {coFloatsOrPercents, new ConfigOptionFloatsOrPercentsNullable(1, ConfigOptionFloatsOrPercentsNullable::nil_value())}
    };
    if (m_back_to_sys) {
        if (opt_key == opt_id) {
            for (auto config : m_object_configs)
                config.second->erase(opt_key);
        } else {
            for (auto config : m_object_configs) {
                auto opt  = config.second->option(opt_key);
                if (opt) {
                    auto opt2 = opt->clone();
                    dynamic_cast<ConfigOptionVectorBase *>(opt2)->resize(tab_opt->size());
                    dynamic_cast<ConfigOptionVectorBase *>(opt2)->set_at(null_vecs[tab_opt->type()], opt_index, 0);
                    if (opt2->is_nil()) {
                        delete opt2;
                        config.second->erase(opt_key);
                    } else {
                        config.second->set_key_value(opt_key, opt2);
                    }
                }
            }
        }
        m_all_keys.erase(std::remove(m_all_keys.begin(), m_all_keys.end(), opt_id2), m_all_keys.end());
    } else if (set) {
        if (opt_key == opt_id) {
            for (auto config : m_object_configs)
                config.second->apply_only(*m_config, {opt_key});
        } else {
            for (auto config : m_object_configs) {
                auto opt = config.second->option(opt_key);
                auto opt2 = opt ? opt->clone() : null_vecs[tab_opt->type()]->clone();
                dynamic_cast<ConfigOptionVectorBase *>(opt2)->resize(tab_opt->size());
                dynamic_cast<ConfigOptionVectorBase *>(opt2)->set_at(tab_opt, opt_index, opt_index);
                config.second->set_key_value(opt_key, opt2);
            }
        }
        m_all_keys = concat(m_all_keys, {opt_id2});
    }
    if (inull != m_null_keys.end())
        m_null_keys.erase(inull);
    if (m_back_to_sys || set) update_changed_ui();
    m_back_to_sys = false;
    TabPrint::on_value_change(opt_id, value);
    for (auto config : m_object_configs) {
        config.second->touch();
        notify_changed(config.first);
    }
    wxGetApp().params_panel()->notify_object_config_changed();
}

void TabPrintModel::reload_config()
{
    TabPrint::reload_config();
    if (m_active_page) {
        auto null_keys = m_null_keys;
        filter_diff_option(null_keys);
        for (auto k : null_keys) {
            auto f = m_active_page->get_field(k);
            if (f) f->set_value(boost::any(), false);
        }
    }
    auto keys          = m_config_manipulation.applying_keys();
    bool super_changed = false;
    for (auto & k : keys) {
        if (has_key(k)) {
            auto inull = std::find(m_null_keys.begin(), m_null_keys.end(), k);
            bool set   = *m_config->option(k) != *m_prints.get_selected_preset().config.option(k) || inull != m_null_keys.end();
            if (set) {
                for (auto config : m_object_configs)
                    config.second->apply_only(*m_config, {k});
                m_all_keys = concat(m_all_keys, {k});
            }
            if (inull != m_null_keys.end()) m_null_keys.erase(inull);
        } else {
            m_parent_tab->m_config->apply_only(*m_config, {k});
            super_changed = true;
        }
    }
    if (super_changed) {
        m_parent_tab->update_dirty();
        m_parent_tab->reload_config();
        m_parent_tab->update();
    }
}

void TabPrintModel::update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options)
{
    dirty_options = concat(dirty_options, m_null_keys);
    nonsys_options = concat(nonsys_options, m_null_keys);
    nonsys_options = concat(nonsys_options, m_all_keys);
}

TabPrintScope::TabPrintScope(ParamsPanel* parent)
    : TabPrintModel(parent, plate_process_edit_keys())
{
    m_parent_tab = wxGetApp().get_tab(Preset::TYPE_PRINT);
}

void TabPrintScope::build()
{
    // create_preset_tab can activate a page while it builds the navigation.
    // Give those fields complete defaults before any scope is selected.
    m_inherited = *m_parent_tab->get_config();
    m_prints.get_selected_preset().config = m_inherited;
    m_prints.get_edited_preset().config = m_inherited;
    TabPrintModel::build();
    for (auto& page : m_pages) for (auto& group : page->m_optgroups) {
        group->m_get_sys_config = [this] { return m_inherited; };
        group->m_get_initial_config = [this] { return m_inherited; };
        group->m_revert_to_source = [this](const std::string& key) {
            const auto generation = wxGetApp().sidebar().settings_edit_generation();
            CallAfter([key, generation] {
                if (wxGetApp().is_closing() || generation != wxGetApp().sidebar().settings_edit_generation()) return;
                wxGetApp().sidebar().apply_scope_setting(key, nullptr, true);
                wxGetApp().sidebar().update_settings_scope(true);
            });
            return true;
        };
    }
}

void TabPrintScope::load_scope(const DynamicPrintConfig& values, const DynamicPrintConfig& inherited,
                              const DynamicPrintConfig& overrides, const std::vector<std::string>& mixed,
                              const std::vector<std::string>& mixed_inherited)
{
    m_inherited = inherited;
    m_prints.get_selected_preset().config = inherited;
    *m_config = values;
    m_all_keys = overrides.keys();
    m_null_keys = mixed;
    m_mixed_inherited = mixed_inherited;
    update();
    reload_config();
}

void TabPrintScope::update_custom_dirty(std::vector<std::string>& dirty_options, std::vector<std::string>& nonsys_options)
{
    TabPrintModel::update_custom_dirty(dirty_options, nonsys_options);
    // The baseline shown is the first plate's. When plates inherit different
    // values, a value set here changes at least one of them.
    dirty_options = concat(dirty_options, m_mixed_inherited);
    dirty_options = concat(dirty_options, m_all_keys);
}

void TabPrintScope::update()
{
    toggle_options();
    update_dirty();
}

void TabPrintScope::reload_config()
{
    TabPrint::reload_config();
    if (m_active_page) for (const auto& key : m_null_keys)
        if (auto* field = m_active_page->get_field(key)) field->set_value(boost::any{}, false);
}

void TabPrintScope::activate_selected_page(std::function<void()> throw_if_canceled)
{
    Tab::activate_selected_page(throw_if_canceled);
    reload_config();
}

void TabPrintScope::on_value_change(const std::string& key, const boost::any&)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    const bool inherit = m_back_to_sys;
    m_back_to_sys = false;
    const auto* option = m_config->option(key);
    std::shared_ptr<const ConfigOption> value(option ? option->clone() : nullptr);
    // Applying can report an error, take a snapshot and reload the print settings,
    // and rebinding the scope can rebuild this page. Finish the field event first.
    const auto generation = wxGetApp().sidebar().settings_edit_generation();
    CallAfter([this, key, value, inherit, generation] {
        if (IsBeingDeleted() || wxGetApp().is_closing() || generation != wxGetApp().sidebar().settings_edit_generation()) return;
        wxGetApp().sidebar().apply_scope_setting(key, value.get(), inherit);
        wxGetApp().sidebar().update_settings_scope(true);
    });
}

void TabPrintScope::reset_model_config()
{
    const auto generation = wxGetApp().sidebar().settings_edit_generation();
    CallAfter([this, generation] {
        if (IsBeingDeleted() || wxGetApp().is_closing() || generation != wxGetApp().sidebar().settings_edit_generation()) return;
        wxGetApp().sidebar().apply_scope_setting({}, nullptr, true);
        wxGetApp().sidebar().update_settings_scope(true);
    });
}

//BBS: GUI refactor
TabPrintPlate::TabPrintPlate(ParamsPanel* parent) :
    TabPrintModel(parent, plate_keys)
{
    m_parent_tab = wxGetApp().get_tab(Preset::TYPE_PRINT);
    m_type = Preset::TYPE_PLATE;
    m_keys = concat(m_keys, plate_keys);
}

void TabPrintPlate::build()
{
    m_presets = &m_prints;
    load_initial_data();

    m_config->option("curr_bed_type", true);
    if (m_preset_bundle->project_config.has("curr_bed_type")) {
        BedType global_bed_type = m_preset_bundle->project_config.opt_enum<BedType>("curr_bed_type");
        global_bed_type = BedType(global_bed_type - 1);
        m_config->set_key_value("curr_bed_type", new ConfigOptionEnum<BedType>(global_bed_type));
    }
    m_config->option("first_layer_sequence_choice", true);
    m_config->option("first_layer_print_sequence", true);
    m_config->option("other_layers_print_sequence", true);
    m_config->option("other_layers_sequence_choice", true);

    auto page = add_options_page(L("Plate Settings"), "empty");
    auto optgroup = page->new_optgroup("");
    optgroup->append_single_option_line("curr_bed_type");
    optgroup->append_single_option_line("skirt_start_angle");
    optgroup->append_single_option_line("print_sequence");
    optgroup->append_single_option_line("spiral_mode");
    optgroup->append_single_option_line("use_nonplanar_layers");
    optgroup->append_single_option_line("first_layer_sequence_choice");
    optgroup->append_single_option_line("other_layers_sequence_choice");

    for (auto& line : const_cast<std::vector<Line>&>(optgroup->get_lines())) {
        line.undo_to_sys = true;
    }
    optgroup->have_sys_config = [this] { m_back_to_sys = true; return true; };
}

void TabPrintPlate::reset_model_config()
{
    if (m_object_configs.empty()) return;
    auto *plater = wxGetApp().plater();
    plater->take_snapshot(std::string("Reset Options"));
    for (auto plate_item : m_object_configs) {
        auto rmkeys = intersect(m_keys, plate_item.second->keys());
        for (auto& k : rmkeys) {
            plate_item.second->erase(k);
        }
        auto plate = dynamic_cast<PartPlate*>(plate_item.first);
        if (std::find(rmkeys.begin(), rmkeys.end(), "use_nonplanar_layers") != rmkeys.end()) {
            plater->get_partplate_list().process().record_option(plate->get_index(), "use_nonplanar_layers", nullptr);
            plate->update_slice_result_valid_state(false);
            plater->set_plater_dirty(true);
            plater->schedule_background_process();
        }
        plate->reset_bed_type();
        plate->reset_skirt_start_angle();
        plate->set_print_seq(PrintSequence::ByDefault);
        plate->set_first_layer_print_sequence({});
        plate->set_other_layers_print_sequence({});
        plate->set_spiral_vase_mode(false, true);
        notify_changed(plate_item.first);
    }
    update_model_config();
    wxGetApp().mainframe->on_config_changed(m_config);
}

void TabPrintPlate::on_value_change(const std::string& opt_key, const boost::any& value)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    auto k = opt_key;
    if (m_config_manipulation.is_applying()) {
        return;
    }
    if (!has_key(k))
        return;
    if (!m_object_configs.empty())
        wxGetApp().plater()->take_snapshot((boost::format("Change Option %s") % k).str());
    bool set = true;
    if (m_back_to_sys) {
        for (auto plate_item : m_object_configs) {
            plate_item.second->erase(k);
            auto plate = dynamic_cast<PartPlate*>(plate_item.first);
            if (k == "curr_bed_type")
                plate->reset_bed_type();
            if (k == "skirt_start_angle")
                plate->config()->erase("skirt_start_angle");
            if (k == "print_sequence")
                plate->set_print_seq(PrintSequence::ByDefault);
            if (k == "first_layer_sequence_choice")
                plate->set_first_layer_print_sequence({});
            if (k == "other_layers_sequence_choice")
                plate->set_other_layers_print_sequence({});
            if (k == "spiral_mode")
                plate->set_spiral_vase_mode(false, true);
        }
        m_all_keys.erase(std::remove(m_all_keys.begin(), m_all_keys.end(), k), m_all_keys.end());
    }
    else if (set) {
        for (auto plate_item : m_object_configs) {
            plate_item.second->apply_only(*m_config, { k });
            auto plate = dynamic_cast<PartPlate*>(plate_item.first);
            BedType bed_type;
            PrintSequence print_seq;
            LayerSeq first_layer_seq_choice;
            LayerSeq other_layer_seq_choice;
            if (k == "curr_bed_type") {
                bed_type = m_config->opt_enum<BedType>("curr_bed_type");
                plate->set_bed_type(BedType(bed_type));
            }
            if (k == "skirt_start_angle") {
                float angle = m_config->opt_float("skirt_start_angle");
                plate->config()->set_key_value("skirt_start_angle", new ConfigOptionFloat(angle));
            }
            if (k == "print_sequence") {
                print_seq = m_config->opt_enum<PrintSequence>("print_sequence");
                plate->set_print_seq(print_seq);
            }
            if (k == "first_layer_sequence_choice") {
                first_layer_seq_choice = m_config->opt_enum<LayerSeq>("first_layer_sequence_choice");
                if (first_layer_seq_choice == LayerSeq::flsAuto) {
                    plate->set_first_layer_print_sequence({});
                }
                else if (first_layer_seq_choice == LayerSeq::flsCustomize) {
                    const DynamicPrintConfig& plate_config = plate_item.second->get();
                    if (!plate_config.has("first_layer_print_sequence")) {
                        std::vector<int> initial_sequence;
                        for (int i = 0; i < wxGetApp().filaments_cnt(); i++) {
                            initial_sequence.push_back(i + 1);
                        }
                        plate->set_first_layer_print_sequence(initial_sequence);
                    }
                    wxCommandEvent evt(EVT_OPEN_PLATESETTINGSDIALOG);
                    evt.SetInt(plate->get_index());
                    evt.SetString("only_layer_sequence");
                    evt.SetEventObject(wxGetApp().plater());
                    wxPostEvent(wxGetApp().plater(), evt);
                }
            }
            if (k == "other_layers_sequence_choice") {
                other_layer_seq_choice = m_config->opt_enum<LayerSeq>("other_layers_sequence_choice");
                if (other_layer_seq_choice == LayerSeq::flsAuto) {
                    plate->set_other_layers_print_sequence({});
                }
                else if (other_layer_seq_choice == LayerSeq::flsCustomize) {
                    const DynamicPrintConfig& plate_config = plate_item.second->get();
                    if (!plate_config.has("other_layers_print_sequence")) {
                        std::vector<int> initial_sequence;
                        for (int i = 0; i < wxGetApp().filaments_cnt(); i++) {
                            initial_sequence.push_back(i + 1);
                        }
                        std::vector<LayerPrintSequence> initial_layer_sequence{ std::make_pair(std::make_pair(2, INT_MAX), initial_sequence) };
                        plate->set_other_layers_print_sequence(initial_layer_sequence);
                    }
                    wxCommandEvent evt(EVT_OPEN_PLATESETTINGSDIALOG);
                    evt.SetInt(plate->get_index());
                    evt.SetString("only_layer_sequence");
                    evt.SetEventObject(wxGetApp().plater());
                    wxPostEvent(wxGetApp().plater(), evt);
                }
            }
            if (k == "spiral_mode") {
                plate->set_spiral_vase_mode(m_config->opt_bool("spiral_mode"), false);
            }
        }
        m_all_keys = concat(m_all_keys, { k });
    }
    if (m_back_to_sys || set) update_changed_ui();
    // Some native plate options also cascade from process settings.
    // Keep the plate's explicit value in step, or the next cascade refresh
    // would replace the native value. The snapshot above covers this change.
    for (auto plate_item : m_object_configs) {
        auto* plate = dynamic_cast<PartPlate*>(plate_item.first);
        const auto* option = m_back_to_sys ? nullptr : plate_item.second->option(k);
        if (plate && (m_back_to_sys || option))
            wxGetApp().plater()->get_partplate_list().process().record_option(plate->get_index(), k, option);
        if (plate && k == "use_nonplanar_layers") {
            plate->update_slice_result_valid_state(false);
            wxGetApp().plater()->set_plater_dirty(true);
            wxGetApp().plater()->schedule_background_process();
        }
    }
    m_back_to_sys = false;
    for (auto plate_item : m_object_configs) {
        plate_item.second->touch();
        notify_changed(plate_item.first);
    }

    wxGetApp().params_panel()->notify_object_config_changed();
    update();
}

void TabPrintPlate::notify_changed(ObjectBase* object)
{
    auto plate = dynamic_cast<PartPlate*>(object);
    auto objects_list = wxGetApp().obj_list();
    wxDataViewItemArray items;
    objects_list->GetSelections(items);
    for (auto item : items) {
        if (objects_list->GetModel()->GetItemType(item) == itPlate) {
            ObjectDataViewModelNode* node = static_cast<ObjectDataViewModelNode*>(item.GetID());
            if (node)
                node->set_action_icon(!m_all_keys.empty());
        }
    }
}

void TabPrintPlate::update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options)
{
    TabPrintModel::update_custom_dirty(dirty_options, nonsys_options);
    for (auto k : m_all_keys) {
        if (k == "first_layer_sequence_choice" || k == "other_layers_sequence_choice") {
            if (m_config->opt_enum<LayerSeq>("first_layer_sequence_choice") != LayerSeq::flsAuto) {
                dirty_options.push_back(k);
            }
            if (m_config->opt_enum<LayerSeq>("other_layers_sequence_choice") != LayerSeq::flsAuto) {
                dirty_options.push_back(k);
            }
        }
        if (k == "curr_bed_type") {
            DynamicConfig& global_cfg = m_preset_bundle->project_config;
            if (global_cfg.has("curr_bed_type")) {
                BedType global_bed_type = global_cfg.opt_enum<BedType>("curr_bed_type");
                if (m_config->opt_enum<BedType>("curr_bed_type") != global_bed_type) {
                    dirty_options.push_back(k);
                }
            }
        }
    }
}

TabPrintObject::TabPrintObject(ParamsPanel* parent) :
    TabPrintModel(parent, concat(PrintObjectConfig().keys(), PrintRegionConfig().keys()))
{
    m_parent_tab = wxGetApp().get_tab(Preset::TYPE_PRINT);
}

void TabPrintObject::notify_changed(ObjectBase * object)
{
    auto obj = dynamic_cast<ModelObject*>(object);
    wxGetApp().obj_list()->object_config_options_changed({obj, nullptr});
}

//BBS: GUI refactor

TabPrintPart::TabPrintPart(ParamsPanel* parent) :
    TabPrintModel(parent, PrintRegionConfig().keys())
{
    m_parent_tab = wxGetApp().get_model_tab();
}

void TabPrintPart::notify_changed(ObjectBase * object)
{
    auto vol = dynamic_cast<ModelVolume*>(object);
    wxGetApp().obj_list()->object_config_options_changed({vol->get_object(), vol});
}

static std::string layer_height = "layer_height";
TabPrintLayer::TabPrintLayer(ParamsPanel* parent) :
    TabPrintModel(parent, concat({ layer_height }, PrintRegionConfig().keys()))
{
    m_parent_tab = wxGetApp().get_model_tab();
}

void TabPrintLayer::build()
{
    TabPrintModel::build();

    const auto others_page_it = std::find_if(m_pages.begin(), m_pages.end(), [](const PageShp &p) {
        return p->title() == L("Others");
    });
    if (others_page_it == m_pages.end())
        return;

    PageShp page = *others_page_it;
    ConfigOptionsGroupShp optgroup = page->get_optgroup(L("Special mode"));
    if (!optgroup) {
        optgroup = page->new_optgroup(L("Special mode"), L"param_special");
        const auto fuzzy_it = std::find_if(page->m_optgroups.begin(), page->m_optgroups.end(),
            [](const ConfigOptionsGroupShp &og) { return og->title == L("Fuzzy Skin"); });
        if (fuzzy_it != page->m_optgroups.end() && fuzzy_it + 1 != page->m_optgroups.end()) {
            ConfigOptionsGroupShp special_mode = page->m_optgroups.back();
            page->m_optgroups.pop_back();
            page->m_optgroups.insert(fuzzy_it, special_mode);
        }
    }
    optgroup->have_sys_config = [this] { m_back_to_sys = true; return true; };
    optgroup->append_single_option_line("range_spiral_mode", "others_settings_special_mode#spiral-vase");
    optgroup->append_single_option_line("range_spiral_mode_smooth", "others_settings_special_mode#smooth-spiral");
    optgroup->append_single_option_line("range_spiral_max_xy_smoothing", "others_settings_special_mode#max-xy-smoothing");
    optgroup->append_single_option_line("range_spiral_starting_flow_ratio", "others_settings_special_mode#spiral-starting-flow-ratio");
    optgroup->append_single_option_line("range_spiral_finishing_flow_ratio", "others_settings_special_mode#spiral-finishing-flow-ratio");
}

void TabPrintLayer::notify_changed(ObjectBase * object)
{
    for (auto config : m_object_configs) {
        if (!config.second->has(layer_height)) {
            auto option = m_parent_tab->get_config()->option(layer_height);
            config.second->set_key_value(layer_height, option->clone());
        }
        auto objects_list = wxGetApp().obj_list();
        wxDataViewItemArray items;
        objects_list->GetSelections(items);
        for (auto item : items)
            objects_list->add_settings_item(item, &config.second->get());
    }
}

void TabPrintLayer::update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options)
{
    TabPrintModel::update_custom_dirty(dirty_options, nonsys_options);
    auto option = m_parent_tab->get_config()->option(layer_height);
    for (auto config : m_object_configs) {
        if (!config.second->has(layer_height)) {
            config.second->set_key_value(layer_height, option->clone());
            dirty_options.erase(std::remove(dirty_options.begin(), dirty_options.end(), layer_height), dirty_options.end());
            nonsys_options.erase(std::remove(nonsys_options.begin(), nonsys_options.end(), layer_height), nonsys_options.end());
        }
        else if (config.second->opt_float(layer_height) == option->getFloat()) {
            dirty_options.erase(std::remove(dirty_options.begin(), dirty_options.end(), layer_height), dirty_options.end());
            nonsys_options.erase(std::remove(nonsys_options.begin(), nonsys_options.end(), layer_height), nonsys_options.end());
        }
    }
}

bool Tab::validate_custom_gcode(const wxString& title, const std::string& gcode)
{
    std::vector<std::string> tags;
    bool invalid = GCodeProcessor::contains_reserved_tags(gcode, 5, tags, wxGetApp().preset_bundle->is_bbl_vendor());
    if (invalid) {
        std::string lines = ":\n";
        for (const std::string& keyword : tags)
            lines += ";" + keyword + "\n";
        wxString reports = format_wxstr(
            _L_PLURAL("Following line %s contains reserved keywords.\nPlease remove it, or G-code visualization and print time estimation will be broken.",
                      "Following lines %s contain reserved keywords.\nPlease remove them, or G-code visualization and print time estimation will be broken.",
                      tags.size()),
            lines);
        //wxMessageDialog dialog(wxGetApp().mainframe, reports, _L("Found reserved keywords in") + " " + _(title), wxICON_WARNING | wxOK);
        // TRN %1% is the name of the custom G-code setting, e.g. "Machine start G-code".
        MessageDialog dialog(wxGetApp().mainframe, reports, format_wxstr(_L("Reserved keywords found in %1%"), _(title)), wxICON_WARNING | wxOK);
        dialog.ShowModal();
    }
    return !invalid;
}

static void validate_custom_gcode_cb(Tab* tab, const wxString& title, const t_config_option_key& opt_key, const boost::any& value) {
    tab->validate_custom_gcodes_was_shown = !Tab::validate_custom_gcode(title, boost::any_cast<std::string>(value));
    tab->update_dirty();
    tab->on_value_change(opt_key, value);
}

static void validate_custom_gcode_cb(Tab* tab, ConfigOptionsGroupShp opt_group, const t_config_option_key& opt_key, const boost::any& value) {
    tab->validate_custom_gcodes_was_shown = !Tab::validate_custom_gcode(opt_group->title, boost::any_cast<std::string>(value));
    tab->update_dirty();
    tab->on_value_change(opt_key, value);
}

// Orca: names the field the way its page does. The option label alone is ambiguous, as the machine's
// and the filament's custom G-code are both labelled "Start G-code".
static wxString custom_gcode_group_title(const Page* page, const t_config_option_key& opt_key)
{
    if (page)
        for (const auto& opt_group : page->m_optgroups)
            for (const auto& opt : opt_group->opt_map())
                if (opt.second.first == opt_key)
                    return opt_group->title;
    return from_u8(opt_key);
}

void Tab::edit_custom_gcode(const t_config_option_key& opt_key)
{
    EditGCodeDialog dlg = EditGCodeDialog(this, opt_key, get_custom_gcode(opt_key));
    if (dlg.ShowModal() == wxID_OK) {
        const std::string edited_gcode = dlg.get_edited_gcode();
        // Orca: this dialog writes the value straight into the config, bypassing the field's change
        // handler, so the reserved keyword check has to run here as it does when editing in place.
        validate_custom_gcodes_was_shown = !validate_custom_gcode(custom_gcode_group_title(m_active_page, opt_key), edited_gcode);
        set_custom_gcode(opt_key, edited_gcode);
        update_dirty();
        update();
    }
}

const std::string& Tab::get_custom_gcode(const t_config_option_key& opt_key)
{
    return m_config->opt_string(opt_key);
}

void Tab::set_custom_gcode(const t_config_option_key& opt_key, const std::string& value)
{
    DynamicPrintConfig new_conf = *m_config;
    new_conf.set_key_value(opt_key, new ConfigOptionString(value));
    load_config(new_conf);
}

const std::string& TabFilament::get_custom_gcode(const t_config_option_key& opt_key)
{
    return m_config->opt_string(opt_key, unsigned(0));
}

void TabFilament::set_custom_gcode(const t_config_option_key& opt_key, const std::string& value)
{
    std::vector<std::string> gcodes = static_cast<const ConfigOptionStrings*>(m_config->option(opt_key))->values;
    gcodes[0] = value;

    DynamicPrintConfig new_conf = *m_config;
    new_conf.set_key_value(opt_key, new ConfigOptionStrings(gcodes));
    load_config(new_conf);
}

void TabFilament::add_filament_overrides_page()
{
    //BBS
    PageShp page = add_options_page(L("Setting Overrides"), "custom-gcode_setting_override"); // ORCA: icon only visible on placeholders

    const int extruder_idx = 0; // #ys_FIXME

    auto append_retraction_option = [this](ConfigOptionsGroupShp optgroup, const std::string& opt_key, int opt_index)
    {
        Line line {"",""};
        line = optgroup->create_single_option_line(optgroup->get_option(opt_key, opt_index));

        line.near_label_widget = [this, optgroup_wk = ConfigOptionsGroupWkp(optgroup), opt_key, opt_index](wxWindow* parent) {
            auto check_box = new ::CheckBox(parent); // ORCA modernize checkboxes
            check_box->Bind(wxEVT_TOGGLEBUTTON, [this, optgroup_wk, opt_key, opt_index](wxCommandEvent& evt) {
                const bool is_checked = evt.IsChecked();
                if (auto optgroup_sh = optgroup_wk.lock(); optgroup_sh) {
                    if (Field *field = optgroup_sh->get_fieldc(opt_key, opt_index); field != nullptr) {
                        field->toggle(is_checked);

                        if (is_checked) {
                            field->update_na_value(_(L("N/A")));
                            field->set_last_meaningful_value();
                        } else {
                            const std::string printer_opt_key = opt_key.substr(strlen("filament_"));
                            const auto printer_config = m_preset_bundle->printers.get_edited_preset().config;
                            const boost::any printer_config_value = optgroup_sh->get_config_value(printer_config, printer_opt_key, opt_index);
                            field->update_na_value(printer_config_value);
                            field->set_na_value();
                        }
                    }
                }
                evt.Skip();
            }, check_box->GetId());

            m_overrides_options[opt_key] = check_box;
            return check_box;
        };

        optgroup->append_line(line);
    };

    ConfigOptionsGroupShp retraction_optgroup = page->new_optgroup(L("Retraction"), L"param_retraction");
    for (const std::string opt_key : {  "filament_retraction_length",
                                        "filament_z_hop",
                                        "filament_z_hop_types",
                                        "filament_retract_lift_above",
                                        "filament_retract_lift_below",
                                        "filament_retract_lift_enforce",
                                        "filament_retraction_speed",
                                        "filament_deretraction_speed",
                                        "filament_retract_restart_extra",
                                        "filament_retraction_minimum_travel",
                                        "filament_retract_when_changing_layer",
                                        "filament_wipe",
                                        // BBS
                                        "filament_wipe_distance",
                                        "filament_retract_before_wipe",
                                        // Orca
                                        "filament_retract_after_wipe",
                                        // BBS
                                        "filament_long_retractions_when_cut",
                                        "filament_retraction_distances_when_cut"
                                        //SoftFever
                                        // "filament_seam_gap"
                                     })
        append_retraction_option(retraction_optgroup, opt_key, extruder_idx);

    ConfigOptionsGroupShp toolchange_optgroup = page->new_optgroup(L("Retraction when switching material"), L"param_retraction_material_change");
    for (const std::string opt_key : {  "filament_retract_length_toolchange",
                                        "filament_retract_restart_extra_toolchange"
                                     })
        append_retraction_option(toolchange_optgroup, opt_key, extruder_idx);

    ConfigOptionsGroupShp ironing_optgroup = page->new_optgroup(L("Ironing"), L"param_ironing");
    auto append_ironing_option = [this, ironing_optgroup](const std::string& opt_key, int opt_index)
    {
        Line line {"",""};
        line = ironing_optgroup->create_single_option_line(ironing_optgroup->get_option(opt_key, opt_index));

        line.near_label_widget = [this, optgroup_wk = ConfigOptionsGroupWkp(ironing_optgroup), opt_key, opt_index](wxWindow* parent) {
            auto check_box = new ::CheckBox(parent); // ORCA modernize checkboxes
            check_box->Bind(wxEVT_TOGGLEBUTTON, [this, optgroup_wk, opt_key, opt_index](wxCommandEvent& evt) {
                const bool is_checked = evt.IsChecked();
                if (auto optgroup_sh = optgroup_wk.lock(); optgroup_sh) {
                    if (Field *field = optgroup_sh->get_fieldc(opt_key, opt_index); field != nullptr) {
                        field->toggle(is_checked);

                        const std::string process_opt_key = opt_key.substr(strlen("filament_"));
                        const auto process_config = m_preset_bundle->prints.get_edited_preset().config;
                        const ConfigOption *process_option = process_config.option(process_opt_key);
                        const auto *process_vector = dynamic_cast<const ConfigOptionVectorBase*>(process_option);
                        const size_t target_index = opt_index < 0 ? 0 : static_cast<size_t>(opt_index);
                        bool has_process_value = process_option != nullptr;
                        if (has_process_value) {
                            if (process_vector != nullptr) {
                                has_process_value = target_index < process_vector->size() && !process_vector->is_nil(target_index);
                            } else {
                                has_process_value = !process_option->is_nil();
                            }
                        }

                        if (is_checked) {
                            bool applied_value = false;
                            if (has_process_value && process_option != nullptr) {
                                if (ConfigOption *filament_option = m_config->option(opt_key)) {
                                    if (auto filament_vector = dynamic_cast<ConfigOptionVectorBase*>(filament_option)) {
                                        std::unique_ptr<ConfigOption> process_clone(process_option->clone());
                                        size_t source_index = 0;
                                        if (process_vector != nullptr)
                                            source_index = target_index;

                                        filament_vector->set_at(process_clone.get(), target_index, source_index);

                                        const boost::any filament_config_value = optgroup_sh->get_config_value(*m_config, opt_key, opt_index);
                                        field->set_value(filament_config_value, false);
                                        field->update_na_value(_(L("N/A")));
                                        applied_value = true;
                                    }
                                }
                            }

                            if (applied_value)
                                field->set_last_meaningful_value();
                            else {
                                field->update_na_value(_(L("N/A")));
                                field->set_na_value();
                            }
                        } else {
                            if (has_process_value) {
                                const boost::any process_config_value = optgroup_sh->get_config_value(process_config, process_opt_key, opt_index);
                                field->update_na_value(process_config_value);
                            } else {
                                field->update_na_value(_(L("N/A")));
                            }
                            field->set_na_value();

                            if (ConfigOption *filament_option = m_config->option(opt_key)) {
                                if (auto filament_vector = dynamic_cast<ConfigOptionVectorBase*>(filament_option))
                                    filament_vector->set_at_to_nil(target_index);
                            }
                        }
                    }
                }
                evt.Skip();
            }, check_box->GetId());

            m_overrides_options[opt_key] = check_box;
            return check_box;
        };

        ironing_optgroup->append_line(line);
    };

    for (const std::string opt_key : {  "filament_ironing_flow",
                                        "filament_ironing_spacing",
                                        "filament_ironing_inset",
                                        "filament_ironing_speed"
                                     })
        append_ironing_option(opt_key, extruder_idx);
}

void TabFilament::update_filament_overrides_page(const DynamicPrintConfig* printers_config)
{
    if (!m_active_page || m_active_page->title() != "Setting Overrides")
        return;

    //BBS: GUI refactor
    if (m_overrides_options.size() <= 0)
        return;

    Page* page = m_active_page;

    const auto og_it = std::find_if(page->m_optgroups.begin(), page->m_optgroups.end(), [](const ConfigOptionsGroupShp og) { return og->title == "Retraction"; });
    if (og_it == page->m_optgroups.end())
        return;
    ConfigOptionsGroupShp optgroup = *og_it;

    std::vector<std::string> opt_keys = {   "filament_retraction_length",
                                            "filament_z_hop",
                                            "filament_z_hop_types",
                                            "filament_retract_lift_above",
                                            "filament_retract_lift_below",
                                            "filament_retract_lift_enforce",
                                            "filament_retraction_speed",
                                            "filament_deretraction_speed",
                                            "filament_retract_restart_extra",
                                            "filament_retract_length_toolchange",
                                            "filament_retract_restart_extra_toolchange",
                                            "filament_retraction_minimum_travel",
                                            "filament_retract_when_changing_layer",
                                            "filament_wipe",
                                            // BBS
                                            "filament_wipe_distance",
                                            "filament_retract_before_wipe",
                                            // Orca
                                            "filament_retract_after_wipe",
                                            // BBS
                                            "filament_long_retractions_when_cut",
                                            "filament_retraction_distances_when_cut"
                                            //SoftFever
                                            // "filament_seam_gap"
                                        };

    const int selection = m_variant_combo ? m_variant_combo->GetSelection() : 0;
    auto opt = dynamic_cast<ConfigOptionVectorBase *>(m_config->option("filament_retraction_length"));
    const int extruder_idx = selection < 0 || selection >= static_cast<int>(opt->size()) ? 0 : selection;

    const bool have_retract_length = dynamic_cast<ConfigOptionVectorBase *>(m_config->option("filament_retraction_length"))->is_nil(extruder_idx) ||
                                     m_config->opt_float("filament_retraction_length", extruder_idx) > 0;
    const wxString retraction_reason = _L("Set the filament retraction length above zero, or use the printer's value, to edit this setting.");

    for (const std::string& opt_key : opt_keys)
    {
        const bool dependency_enabled = opt_key == "filament_retraction_length" || have_retract_length;
        bool is_checked = dependency_enabled;
        m_overrides_options[opt_key]->Enable(is_checked);

        is_checked &= !dynamic_cast<ConfigOptionVectorBase*>(m_config->option(opt_key))->is_nil(extruder_idx);
        m_overrides_options[opt_key]->SetValue(is_checked);

        // the toolchange overrides live in their own optgroup, so search the whole page
        Field* field = page->get_field(opt_key, 0);
        if (field == nullptr) continue;

        if (opt_key == "filament_long_retractions_when_cut") {
            int machine_enabled_level = printers_config->option<ConfigOptionInt>(
                "enable_long_retraction_when_cut")->value;
            bool machine_enabled = machine_enabled_level == LongRectrationLevel::EnableFilament;
                toggle_line(opt_key, machine_enabled, extruder_idx + 256,
                    _L("The printer profile must allow filament overrides for long retraction when cutting."));
            field->toggle(is_checked && machine_enabled);
        } else if (opt_key == "filament_retraction_distances_when_cut") {
            int machine_enabled_level = printers_config->option<ConfigOptionInt>(
                "enable_long_retraction_when_cut")->value;
            bool machine_enabled = machine_enabled_level == LongRectrationLevel::EnableFilament;
            bool filament_enabled = m_config->option<ConfigOptionBools>("filament_long_retractions_when_cut")->values[extruder_idx] == 1;
            toggle_line(opt_key, filament_enabled && machine_enabled, extruder_idx + 256,
                _L("Allow long retraction when cutting in the printer profile and enable it in the filament profile to use this setting."));
            field->toggle(is_checked && filament_enabled && machine_enabled);
        } else {
            if (!is_checked) {
                const std::string printer_opt_key = opt_key.substr(strlen("filament_"));
                boost::any printer_config_value = optgroup->get_config_value(*printers_config, printer_opt_key, extruder_idx);
                field->update_na_value(printer_config_value);
                field->set_value(printer_config_value, false);
            }

            field->toggle(is_checked);
        }

        // An unchecked override is intentional; only dependency restrictions need an explanation.
        m_option_state_registry.set_enabled(opt_key, dependency_enabled, retraction_reason);
        update_option_tooltip(field, m_option_state_registry.description(opt_key));
    }

    // Handle ironing overrides
    const auto og_ironing_it = std::find_if(page->m_optgroups.begin(), page->m_optgroups.end(), [](const ConfigOptionsGroupShp og) { return og->title == "Ironing"; });
    if (og_ironing_it != page->m_optgroups.end())
    {
        ConfigOptionsGroupShp ironing_optgroup = *og_ironing_it;

        std::vector<std::string> ironing_opt_keys = {
            "filament_ironing_flow",
            "filament_ironing_spacing",
            "filament_ironing_inset",
            "filament_ironing_speed"
        };

        for (const std::string& opt_key : ironing_opt_keys)
        {
            if (m_overrides_options.find(opt_key) == m_overrides_options.end())
                continue;

            bool is_checked = !dynamic_cast<ConfigOptionVectorBase*>(m_config->option(opt_key))->is_nil(extruder_idx);
            m_overrides_options[opt_key]->Enable(true);
            m_overrides_options[opt_key]->SetValue(is_checked);

            Field* field = ironing_optgroup->get_fieldc(opt_key, 0);
            if (field == nullptr) continue;

            if (!is_checked) {
                // Get the default value from the process config (ironing_* without filament_ prefix)
                const std::string process_opt_key = opt_key.substr(strlen("filament_"));
                const auto process_config = m_preset_bundle->prints.get_edited_preset().config;
                const boost::any process_config_value = ironing_optgroup->get_config_value(process_config, process_opt_key, 0);
                field->update_na_value(process_config_value);
                field->set_value(process_config_value, false);
            }

            field->toggle(is_checked);
        }
    }
}

void TabFilament::build()
{
    m_presets = publish_presets() ? publish_presets() : &m_preset_bundle->filaments;
    load_initial_data();

    auto page = add_options_page(L("Filament"), "custom-gcode_filament"); // ORCA: icon only visible on placeholders
        //BBS
        auto optgroup = page->new_optgroup(L("Basic information"), L"param_information");
        optgroup->append_single_option_line("filament_type", "material_basic_information#type"); // ORCA use same width with other elements
        optgroup->append_single_option_line("filament_vendor", "material_basic_information#vendor");
        optgroup->append_single_option_line("filament_soluble", "material_basic_information#soluble-material");
        // BBS
        optgroup->append_single_option_line("filament_is_support", "material_basic_information#support-material");
        optgroup->append_single_option_line("filament_change_length", "material_basic_information#filament-ramming-length");

        //optgroup->append_single_option_line("filament_colour");
        optgroup->append_single_option_line("required_nozzle_HRC", "material_basic_information#required-nozzle-hrc");
        optgroup->append_single_option_line("default_filament_colour", "material_basic_information#default-color");
        optgroup->append_single_option_line("filament_diameter", "material_basic_information#diameter");
        optgroup->append_single_option_line("filament_adhesiveness_category", "material_basic_information#adhesiveness-category");

        optgroup->append_single_option_line("filament_density", "material_basic_information#density");
        optgroup->append_single_option_line("filament_shrink", "material_basic_information#shrinkage-xy");
        optgroup->append_single_option_line("filament_shrinkage_compensation_z", "material_basic_information#shrinkage-z");
        optgroup->append_single_option_line("filament_cost", "material_basic_information#price");
        //BBS
        optgroup->append_single_option_line("temperature_vitrification", "material_basic_information#softening-temperature");
        optgroup->append_single_option_line("idle_temperature", "material_basic_information#idle-temperature");
        Line line = { L("Recommended nozzle temperature"), L("Recommended nozzle temperature range of this filament. 0 means not set") };
        line.append_option(optgroup->get_option("nozzle_temperature_range_low", 0));
        line.append_option(optgroup->get_option("nozzle_temperature_range_high", 0));
        optgroup->append_line(line);

        optgroup->m_on_change = [this, optgroup](t_config_option_key opt_key, boost::any value) {
            DynamicPrintConfig &filament_config = *m_config;

            update_dirty();
            const std::string opt_key_without_idx = opt_key.substr(0, opt_key.find('#'));
            if (!m_postpone_update_ui && (opt_key_without_idx == "nozzle_temperature_range_low" || opt_key_without_idx == "nozzle_temperature_range_high")) {
                m_config_manipulation.check_nozzle_recommended_temperature_range(&filament_config, selected_variant_index());
            }
            on_value_change(opt_key, value);
        };

        // Orca: New section to focus on flow rate and PA to declutter general section
        optgroup = page->new_optgroup(L("Flow ratio and Pressure Advance"), L"param_flow_ratio_and_pressure_advance");
        optgroup->append_single_option_line("pellet_flow_coefficient", "printer_basic_information_advanced#pellet-modded-printer");
        optgroup->append_single_option_line("filament_flow_ratio", "material_flow_ratio_and_pressure_advance#flow-ratio", 0);

        optgroup->append_single_option_line("enable_pressure_advance", "material_flow_ratio_and_pressure_advance#pressure-advance", 0);
        optgroup->append_single_option_line("pressure_advance", "material_flow_ratio_and_pressure_advance#pressure-advance", 0);

        // Orca: adaptive pressure advance and calibration model
        optgroup->append_single_option_line("adaptive_pressure_advance", "material_flow_ratio_and_pressure_advance#enable-adaptive-pressure-advance-beta", 0);
        optgroup->append_single_option_line("adaptive_pressure_advance_overhangs", "material_flow_ratio_and_pressure_advance#enable-adaptive-pressure-advance-for-overhangs-beta", 0);
        optgroup->append_single_option_line("adaptive_pressure_advance_bridges", "material_flow_ratio_and_pressure_advance#pressure-advance-for-bridges", 0);

        Option option = optgroup->get_option("adaptive_pressure_advance_model", 0);
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = 15;
        optgroup->append_single_option_line(option);
        optgroup->m_on_change = [this](const t_config_option_key& opt_key, const boost::any& value) {
            DynamicPrintConfig& filament_config = *m_config;

            update_dirty();
            if (opt_key.substr(0, opt_key.find('#')) == "adaptive_pressure_advance_model")
                m_config_manipulation.check_adaptive_pressure_advance_model(&filament_config, selected_variant_index());

            on_value_change(opt_key, value);
        };
        //

        optgroup = page->new_optgroup(L("Print chamber temperature"), L"param_chamber_temp");
        optgroup->append_single_option_line("activate_chamber_temp_control", "material_temperatures#print-chamber-temperature");
        line = { L("Chamber temperature"), L("Target chamber temperature, and the minimal chamber temperature at which printing should start") };
        line.label_path = "material_temperatures#print-chamber-temperature";
        Option chamber_temp_target_opt = optgroup->get_option("chamber_temperature");
        chamber_temp_target_opt.opt.label = L("Target");
        line.append_option(chamber_temp_target_opt);
        Option chamber_min_temp_opt = optgroup->get_option("chamber_minimal_temperature");
        chamber_min_temp_opt.opt.label = L("Minimal");
        line.append_option(chamber_min_temp_opt);
        optgroup->append_line(line);
        optgroup->m_on_change = [this](t_config_option_key opt_key, boost::any value) {
            DynamicPrintConfig& filament_config = *m_config;

            update_dirty();
            if (opt_key == "chamber_temperature") {
                m_config_manipulation.check_chamber_temperature(&filament_config);
                m_config_manipulation.check_chamber_minimal_temperature(&filament_config);
            }
            else if (opt_key == "chamber_minimal_temperature") {
                m_config_manipulation.check_chamber_minimal_temperature(&filament_config);
            }

            on_value_change(opt_key, value);
        };

        optgroup = page->new_optgroup(L("Print temperature"), L"param_extruder_temp");
        line = { L("Nozzle"), L("Nozzle temperature when printing") };
        line.label_path = "material_temperatures#nozzle";
        line.append_option(optgroup->get_option("nozzle_temperature_initial_layer", 0));
        line.append_option(optgroup->get_option("nozzle_temperature", 0));
        optgroup->append_line(line);

        optgroup = page->new_optgroup(L("Bed temperature"), L"param_bed_temp");
        line = { L("Cool Plate (SuperTack)"),
                 L("Bed temperature when the Cool Plate SuperTack is installed. A value of 0 means the filament does not support printing on the Cool Plate SuperTack.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("supertack_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("supertack_plate_temp"));
        optgroup->append_line(line);

        line = { L("Cool Plate"),
                 L("This is the bed temperature when the Cool Plate is installed. A value of 0 means the filament does not support printing on the Cool Plate.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("cool_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("cool_plate_temp"));
        optgroup->append_line(line);

        line = { L("Textured Cool Plate"),
                 L("This is the bed temperature when the Textured Cool Plate is installed. A value of 0 means the filament does not support printing on the Textured Cool Plate.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("textured_cool_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("textured_cool_plate_temp"));
        optgroup->append_line(line);

        line = { L("Engineering Plate"),
                 L("This is the bed temperature when the engineering plate is installed. A value of 0 means the filament does not support printing on the Engineering Plate.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("eng_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("eng_plate_temp"));
        optgroup->append_line(line);

        line = { L("Smooth PEI Plate / High Temp Plate"),
                 L("This is the bed temperature when the Smooth PEI Plate/High Temperature Plate is installed. A value of 0 means the filament does not support printing on the Smooth PEI Plate/High Temp Plate.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("hot_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("hot_plate_temp"));
        optgroup->append_line(line);

        line = { L("Textured PEI Plate"),
                 L("This is the bed temperature when the Textured PEI Plate is installed. A value of 0 means the filament does not support printing on the Textured PEI Plate.") };
        line.label_path = "material_temperatures#bed";
        line.append_option(optgroup->get_option("textured_plate_temp_initial_layer"));
        line.append_option(optgroup->get_option("textured_plate_temp"));
        optgroup->append_line(line);

        optgroup->m_on_change = [this](t_config_option_key opt_key, boost::any value)
        {
            DynamicPrintConfig& filament_config = *m_config;

            update_dirty();
            const std::string opt_key_without_idx = opt_key.substr(0, opt_key.find('#'));
            /*if (opt_key == "cool_plate_temp" || opt_key == "cool_plate_temp_initial_layer") {
                m_config_manipulation.check_bed_temperature_difference(BedType::btPC, &filament_config);
            }
            else if (opt_key == "eng_plate_temp" || opt_key == "eng_plate_temp_initial_layer") {
                m_config_manipulation.check_bed_temperature_difference(BedType::btEP, &filament_config);
            }
            else if (opt_key == "hot_plate_temp" || opt_key == "hot_plate_temp_initial_layer") {
                m_config_manipulation.check_bed_temperature_difference(BedType::btPEI, &filament_config);
            }
            else if (opt_key == "textured_plate_temp" || opt_key == "textured_plate_temp_initial_layer") {
                m_config_manipulation.check_bed_temperature_difference(BedType::btPTE, &filament_config);
            }
            else */if (opt_key_without_idx == "nozzle_temperature") {
                m_config_manipulation.check_nozzle_temperature_range(&filament_config, selected_variant_index());
            }
            else if (opt_key_without_idx == "nozzle_temperature_initial_layer") {
                m_config_manipulation.check_nozzle_temperature_initial_layer_range(&filament_config, selected_variant_index());
            }

            on_value_change(opt_key, value);
        };

        //BBS
        optgroup = page->new_optgroup(L("Volumetric speed limitation"), L"param_volumetric_speed");
        optgroup->append_single_option_line("filament_adaptive_volumetric_speed", "material_volumetric_speed_limitation#adaptive-volumetric-speed", 0);
        optgroup->append_single_option_line("filament_max_volumetric_speed", "material_volumetric_speed_limitation#max-volumetric-speed", 0);
        optgroup->append_single_option_line("filament_max_external_volumetric_speed", "material_volumetric_speed_limitation#max-external-volumetric-speed", 0);

        //line = { "", "" };
        //line.full_width = 1;
        //line.widget = [this](wxWindow* parent) {
        //    return description_line_widget(parent, &m_volumetric_speed_description_line);
        //};
        //optgroup->append_line(line);

    page = add_options_page(L("Cooling"), "custom-gcode_cooling_fan"); // ORCA: icon only visible on placeholders

        //line = { "", "" };
        //line.full_width = 1;
        //line.widget = [this](wxWindow* parent) {
        //    return description_line_widget(parent, &m_cooling_description_line);
        //};
        //optgroup->append_line(line);
        optgroup = page->new_optgroup(L("Cooling for specific layer"), L"param_cooling_specific_layer");
        optgroup->append_single_option_line("close_fan_the_first_x_layers", "material_cooling#no-cooling-for-the-first");
        // ORCA: explicit override for the part cooling fan on layer 0; also anchors the ramp when "Full fan speed at layer" is set.
        optgroup->append_single_option_line("initial_layer_fan_speed", "material_cooling#first-layer-fan-speed");
        optgroup->append_single_option_line("full_fan_speed_layer", "material_cooling#full-fan-speed-at-layer");

        optgroup = page->new_optgroup(L("Part cooling fan"), L"param_cooling_part_fan");
        line = { L("Min fan speed threshold"), L("The part cooling fan will run at the minimum fan speed when the estimated layer time is longer than the threshold value. When the layer time is shorter than the threshold, the fan speed will be interpolated between the minimum and maximum fan speed according to layer printing time.") };
        line.label_path = "material_cooling#material-part-cooling-fan";
        line.append_option(optgroup->get_option("fan_min_speed", 0));
        line.append_option(optgroup->get_option("fan_cooling_layer_time"));
        optgroup->append_line(line);
        line = { L("Max fan speed threshold"), L("The part cooling fan will run at maximum speed when the estimated layer time is shorter than the threshold value.") };
        line.label_path = "material_cooling#material-part-cooling-fan";
        line.append_option(optgroup->get_option("fan_max_speed", 0));
        line.append_option(optgroup->get_option("slow_down_layer_time"));
        optgroup->append_line(line);
        optgroup->append_single_option_line("reduce_fan_stop_start_freq", "material_cooling#keep-fan-always-on");
        optgroup->append_single_option_line("slow_down_for_layer_cooling", "material_cooling#slow-printing-down-for-better-layer-cooling");
        optgroup->append_single_option_line("dont_slow_down_outer_wall", "material_cooling#dont-slow-down-outer-walls");
        optgroup->append_single_option_line("slow_down_min_speed", "material_cooling#min-print-speed");

        optgroup->append_single_option_line("enable_overhang_bridge_fan", "material_cooling#force-cooling-for-overhangs-and-bridges");
        optgroup->append_single_option_line("overhang_fan_threshold", "material_cooling#overhang-cooling-activation-threshold");
        optgroup->append_single_option_line("overhang_fan_speed", "material_cooling#overhangs-and-external-bridges-fan-speed");
        optgroup->append_single_option_line("internal_bridge_fan_speed", "material_cooling#internal-bridges-fan-speed"); // ORCA: Add support for separate internal bridge fan speed control
        optgroup->append_single_option_line("support_material_interface_fan_speed", "material_cooling#support-interface-fan-speed");
        optgroup->append_single_option_line("ironing_fan_speed", "material_cooling#ironing-fan-speed"); // ORCA: Add support for ironing fan speed control

        optgroup = page->new_optgroup(L("Auxiliary part cooling fan"), L"param_cooling_aux_fan");
        optgroup->append_single_option_line("additional_cooling_fan_speed", "material_cooling#auxiliary-part-cooling-fan", 0);

        optgroup = page->new_optgroup(L("Exhaust fan"),L"param_cooling_exhaust");

        optgroup->append_single_option_line("activate_air_filtration", "material_cooling#activate-air-filtration");

        line = {L("During print"), ""};
        line.append_option(optgroup->get_option("activate_air_filtration_during_print"));
        line.append_option(optgroup->get_option("during_print_exhaust_fan_speed"));
        line.label_path = "material_cooling#during-print";
        optgroup->append_line(line);


        line = {L("Complete print"), ""};
        line.append_option(optgroup->get_option("activate_air_filtration_on_completion"));
        line.append_option(optgroup->get_option("complete_print_exhaust_fan_speed"));
        line.label_path = "material_cooling#complete-print";
        optgroup->append_line(line);
        //BBS
        add_filament_overrides_page();
        const int gcode_field_height = 15; // 150
        const int notes_field_height = 25; // 250

        auto edit_custom_gcode_fn = [this](const t_config_option_key& opt_key) { edit_custom_gcode(opt_key); };

    page = add_options_page(L("Advanced"), "custom-gcode_advanced"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Filament start G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("filament_start_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;// 150;
        optgroup->append_single_option_line(option);

        optgroup = page->new_optgroup(L("Change extrusion role G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("filament_change_extrusion_role_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;// 150;
        optgroup->append_single_option_line(option);

        optgroup = page->new_optgroup(L("Filament end G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("filament_end_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;// 150;
        optgroup->append_single_option_line(option);

        optgroup = page->new_optgroup(L("Plugin Configuration"), L"param_gcode");
        optgroup->append_single_option_line("filament_plugin_config_overrides");

    page = add_options_page(L("Multimaterial"), "custom-gcode_multi_material"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Wipe tower parameters"), "param_tower");
        optgroup->append_single_option_line("filament_minimal_purge_on_wipe_tower", "material_multimaterial#multimaterial-wipe-tower-parameters", 0);
        optgroup->append_single_option_line("filament_tower_interface_pre_extrusion_dist", "material_multimaterial#multimaterial-wipe-tower-parameters");
        optgroup->append_single_option_line("filament_tower_interface_pre_extrusion_length", "material_multimaterial#multimaterial-wipe-tower-parameters");
        optgroup->append_single_option_line("filament_tower_ironing_area", "material_multimaterial#multimaterial-wipe-tower-parameters");
        optgroup->append_single_option_line("filament_tower_interface_purge_volume", "material_multimaterial#multimaterial-wipe-tower-parameters");
        optgroup->append_single_option_line("filament_tower_interface_print_temp", "material_multimaterial#multimaterial-wipe-tower-parameters");

        // Orca: the Type 1 prime tower takes its prime volume from each filament, not from the process.
        optgroup = page->new_optgroup(L("Prime volume"), "param_tower");
        optgroup->append_single_option_line("filament_prime_volume", "material_multimaterial#multimaterial-wipe-tower-parameters");
        optgroup->append_single_option_line("filament_prime_volume_nc", "material_multimaterial#multimaterial-wipe-tower-parameters");

        optgroup = page->new_optgroup(L("Multi Filament"));
        // optgroup->append_single_option_line("filament_flush_temp", "", 0);
        // optgroup->append_single_option_line("filament_flush_volumetric_speed", "", 0);
        optgroup->append_single_option_line("long_retractions_when_ec", "material_multimaterial#multi-filament" , 0);
        optgroup->append_single_option_line("retraction_distances_when_ec", "material_multimaterial#multi-filament" , 0);

        optgroup = page->new_optgroup(L("Tool change parameters with single extruder MM printers"), "param_toolchange");
        optgroup->append_single_option_line("filament_loading_speed_start", "material_multimaterial#loading-speed-at-the-start");
        optgroup->append_single_option_line("filament_loading_speed", "material_multimaterial#loading-speed");
        optgroup->append_single_option_line("filament_unloading_speed_start", "material_multimaterial#unloading-speed-at-the-start");
        optgroup->append_single_option_line("filament_unloading_speed", "material_multimaterial#unloading-speed");
        optgroup->append_single_option_line("filament_toolchange_delay", "material_multimaterial#delay-after-unloading");
        optgroup->append_single_option_line("filament_cooling_moves", "material_multimaterial#number-of-cooling-moves");
        optgroup->append_single_option_line("filament_cooling_initial_speed", "material_multimaterial#speed-of-the-first-cooling-move");
        optgroup->append_single_option_line("filament_cooling_final_speed", "material_multimaterial#speed-of-the-last-cooling-move");
        optgroup->append_single_option_line("filament_stamping_loading_speed", "material_multimaterial#stamping-loading-speed");
        optgroup->append_single_option_line("filament_stamping_distance", "material_multimaterial#stamping-distance");
        create_line_with_widget(optgroup.get(), "filament_ramming_parameters", "material_multimaterial#ramming-parameters", [this](wxWindow* parent) {

            // ORCA modernize button style
            Button* btn = new Button(parent, _(L("Set")) + " " + dots);
            btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);

            auto sizer = new wxBoxSizer(wxHORIZONTAL);
            sizer->Add(btn);

            btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) {
                RammingDialog dlg(this,(m_config->option<ConfigOptionStrings>("filament_ramming_parameters"))->get_at(0));
                if (dlg.ShowModal() == wxID_OK) {
                    load_key_value("filament_ramming_parameters", dlg.get_parameters());
                    update_changed_ui();
                }
            });
            return sizer;
        });

        optgroup = page->new_optgroup(L("Tool change parameters with multi extruder MM printers"), "param_toolchange_multi_extruder");
        optgroup->append_single_option_line("filament_multitool_ramming", "material_multimaterial#tool-change-parameters-with-multi-extruder", 0);
        optgroup->append_single_option_line("filament_multitool_ramming_volume", "material_multimaterial#multi-tool-ramming-volume", 0);
        optgroup->append_single_option_line("filament_multitool_ramming_flow", "material_multimaterial#multi-tool-ramming-flow", 0);

    page = add_options_page(L("Dependencies"), "advanced");
        optgroup = page->new_optgroup(L("Compatible printers"), "param_dependencies_printers");
        create_line_with_widget(optgroup.get(), "compatible_printers", "", [this](wxWindow* parent) {
            return compatible_widget_create(parent, m_compatible_printers);
        });

        option = optgroup->get_option("compatible_printers_condition");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "material_dependencies#printer-condition");

        optgroup = page->new_optgroup(L("Compatible process profiles"), "param_dependencies_presets");
        create_line_with_widget(optgroup.get(), "compatible_prints", "", [this](wxWindow* parent) {
            return compatible_widget_create(parent, m_compatible_prints);
        });

        option = optgroup->get_option("compatible_prints_condition");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "material_dependencies#process-condition");

    page = add_options_page(L("Notes"), "custom-gcode_note"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Notes"),"note", 0);
        optgroup->label_width = 0;
        option = optgroup->get_option("filament_notes");
        option.opt.full_width = true;
        option.opt.height = notes_field_height;// 250;
        optgroup->append_single_option_line(option);

        //build_preset_description_line(optgroup.get());
}

// Reload current config (aka presets->edited_preset->config) into the UI fields.
void TabFilament::reload_config()
{
    this->compatible_widget_reload(m_compatible_printers);
    this->compatible_widget_reload(m_compatible_prints);
    Tab::reload_config();

    // Recompute derived override UI from the newly loaded config
    update_filament_overrides_page(&m_preset_bundle->printers.get_edited_preset().config);
}

//void TabFilament::update_volumetric_flow_preset_hints()
//{
//    wxString text;
//    try {
//        text = from_u8(PresetHints::maximum_volumetric_flow_description(*m_preset_bundle));
//    } catch (std::exception &ex) {
//        text = _(L("Volumetric flow hints not available")) + "\n\n" + from_u8(ex.what());
//    }
//    m_volumetric_speed_description_line->SetText(text);
//}

void TabFilament::update_description_lines()
{
    Tab::update_description_lines();

    if (!m_active_page)
        return;

    if (m_active_page->title() == "Cooling" && m_cooling_description_line)
        m_cooling_description_line->SetText(from_u8(PresetHints::cooling_description(m_presets->get_edited_preset())));
    //BBS
    //if (m_active_page->title() == "Filament" && m_volumetric_speed_description_line)
    //    this->update_volumetric_flow_preset_hints();
}

unsigned int TabFilament::selected_variant_index() const
{
    return m_variant_combo ? std::max(0, m_variant_combo->GetSelection()) : 0;
}

void TabFilament::toggle_options()
{
    const unsigned int variant_index = selected_variant_index();
    if (!m_active_page)
        return;
    bool is_BBL_printer = false;
    if (m_preset_bundle) {
        is_BBL_printer = wxGetApp().preset_bundle->is_bbl_vendor();
    }

    auto printer_cfg = m_preset_bundle->printers.get_edited_preset().config;

    if (m_active_page->title() == L("Cooling")) {
        bool has_enable_overhang_bridge_fan = m_config->opt_bool("enable_overhang_bridge_fan", 0);
        for (auto el : {"overhang_fan_speed", "overhang_fan_threshold", "internal_bridge_fan_speed"}) // ORCA: Add support for separate internal bridge fan speed control
            toggle_option(el, has_enable_overhang_bridge_fan, -1, _L("Enable cooling for overhangs and bridges to edit this setting."));

        // Orca: toggle dont slow down for external perimeters if
        bool has_slow_down_for_layer_cooling = m_config->opt_bool("slow_down_for_layer_cooling", 0);
        toggle_option("dont_slow_down_outer_wall", has_slow_down_for_layer_cooling, -1, _L("Enable slowing down for layer cooling to use this setting."));

        // ORCA: First layer fan speed override only makes sense when no layers are gated off ("No cooling for
        // the first" == 0). Otherwise the override would set layer 0 to a non-zero value while the gate forces
        // layers 1..N-1 to zero, producing a confusing non-monotonic profile. When the gate is active we both
        // grey out the UI line and force the underlying value to -1 so the cooling buffer never enters the
        // override branch.
        const int close_fan_first_n = m_config->opt_int("close_fan_the_first_x_layers", 0);
        const bool initial_layer_fan_speed_enabled = close_fan_first_n <= 0;
        toggle_line("initial_layer_fan_speed", initial_layer_fan_speed_enabled, -1,
            _L("Set the number of initial layers without cooling to zero to override the first layer fan speed."));
        if (!initial_layer_fan_speed_enabled) {
            if (auto* opt = dynamic_cast<const ConfigOptionInts*>(m_config->option("initial_layer_fan_speed"))) {
                bool needs_reset = false;
                for (int v : opt->values) {
                    if (v != -1) { needs_reset = true; break; }
                }
                if (needs_reset) {
                    std::vector<int> reset_values(opt->values.size(), -1);
                    m_config->set_key_value("initial_layer_fan_speed", new ConfigOptionInts(reset_values));
                    update_dirty();
                    reload_config();
                }
            }
        }

        toggle_line("additional_cooling_fan_speed", printer_cfg.opt_bool("auxiliary_fan"), 256 + variant_index,
            _L("Enable the auxiliary fan in the printer profile to use this setting."));

        bool support_air_filtration = printer_cfg.opt_bool("support_air_filtration");
        for (auto el : {"activate_air_filtration", "during_print_exhaust_fan_speed", "complete_print_exhaust_fan_speed"})
            toggle_line(el, support_air_filtration, -1, _L("The selected printer does not support air filtration."));

        if (support_air_filtration) {
            bool activate_air_filtration = m_config->opt_bool("activate_air_filtration", 0);
            const wxString air_filtration_reason = _L("Activate air filtration to edit this setting.");
            toggle_option("activate_air_filtration_during_print", activate_air_filtration, -1, air_filtration_reason);
            toggle_option("during_print_exhaust_fan_speed", activate_air_filtration && m_config->opt_bool("activate_air_filtration_during_print", 0), -1,
                _L("Activate air filtration and enable it during printing to edit the exhaust fan speed."));
            toggle_option("activate_air_filtration_on_completion", activate_air_filtration, -1, air_filtration_reason);
            toggle_option("complete_print_exhaust_fan_speed", activate_air_filtration && m_config->opt_bool("activate_air_filtration_on_completion", 0), -1,
                _L("Activate air filtration and enable it on completion to edit the exhaust fan speed."));
        }
    }
    if (m_active_page->title() == L("Filament"))
    {
        bool pa = m_config->opt_bool("enable_pressure_advance", variant_index);
        const wxString pressure_advance_reason = _L("Enable pressure advance to use this setting.");
        toggle_option("pressure_advance", pa, 256 + variant_index, pressure_advance_reason);

        //Orca: Enable the plates that should be visible when multi bed support is enabled or a BBL printer is selected; otherwise, enable only the plate visible for the selected bed type.
        DynamicConfig& proj_cfg               = m_preset_bundle->project_config;
        std::string    bed_temp_1st_layer_key = "";
        if (proj_cfg.has("curr_bed_type"))
        {
            bed_temp_1st_layer_key = get_bed_temp_1st_layer_key(proj_cfg.opt_enum<BedType>("curr_bed_type"));
        }

        const std::vector<std::string> bed_temp_keys = {"supertack_plate_temp_initial_layer", "cool_plate_temp_initial_layer",
                                                        "textured_cool_plate_temp_initial_layer", "eng_plate_temp_initial_layer",
                                                        "textured_plate_temp_initial_layer", "hot_plate_temp_initial_layer"};

        bool support_multi_bed_types = std::find(bed_temp_keys.begin(), bed_temp_keys.end(), bed_temp_1st_layer_key) ==
                                           bed_temp_keys.end() ||
                                       is_BBL_printer || printer_cfg.opt_bool("support_multi_bed_types");

        for (const auto& key : bed_temp_keys)
        {
            toggle_line(key, support_multi_bed_types || bed_temp_1st_layer_key == key, -1,
                _L("Select this bed type or enable support for multiple bed types in the printer profile to show its temperature settings."));
        }



        // Orca: adaptive pressure advance and calibration model
        // If PA is not enabled, disable adaptive pressure advance and hide the model section
        // If adaptive PA is not enabled, hide the adaptive PA model section
        toggle_option("adaptive_pressure_advance", pa, 0, pressure_advance_reason);
        toggle_option("adaptive_pressure_advance_overhangs", pa, 0, pressure_advance_reason);
        bool has_adaptive_pa = m_config->opt_bool("adaptive_pressure_advance", variant_index);
        const wxString adaptive_pressure_advance_reason = _L("Enable pressure advance and adaptive pressure advance to use this setting.");
        toggle_line("adaptive_pressure_advance_overhangs", has_adaptive_pa && pa, 0, adaptive_pressure_advance_reason);
        toggle_line("adaptive_pressure_advance_model", has_adaptive_pa && pa, 0, adaptive_pressure_advance_reason);
        toggle_line("adaptive_pressure_advance_bridges", has_adaptive_pa && pa, 0, adaptive_pressure_advance_reason);

        bool is_pellet_printer = printer_cfg.opt_bool("pellet_modded_printer");
        toggle_line("pellet_flow_coefficient", is_pellet_printer, -1, _L("Enable the pellet printer option in the printer profile to use this setting."));
        toggle_line("filament_diameter", !is_pellet_printer, -1, _L("Filament diameter is unavailable for pellet printers."));

        toggle_line("activate_chamber_temp_control", printer_cfg.opt_bool("support_chamber_temp_control"), -1,
            _L("The selected printer does not support chamber temperature control."));

        std::string volumetric_speed_cos = m_config->opt_string("volumetric_speed_coefficients", variant_index);
        bool enable_fit = volumetric_speed_cos != "0 0 0 0 0 0";
        toggle_option("filament_adaptive_volumetric_speed", enable_fit, 256 + variant_index,
            _L("Set nonzero volumetric speed coefficients before enabling adaptive volumetric speed."));
    }

    if (m_active_page->title() == L("Setting Overrides"))
        update_filament_overrides_page(&printer_cfg);

    if (m_active_page->title() == L("Multimaterial")) {
        // Orca: hide specific settings for BBL printers
        const wxString bambu_printer_reason = _L("This setting is unavailable for Bambu Lab printers.");
        toggle_option("filament_minimal_purge_on_wipe_tower", !is_BBL_printer, 256 + variant_index, bambu_printer_reason);

        // Orca: only the Type 1 prime tower reads these. Bambu Lab printers always use the Type 1 tower. The tower
        // takes the hotend change volume only when two filaments share an extruder but not a nozzle, so only on a
        // printer whose extruder holds several nozzles, as has_multiple_nozzle tells in TabPrinter::on_preset_loaded().
        const bool  type1_tower        = is_BBL_printer || printer_cfg.opt_enum<WipeTowerType>("wipe_tower_type") == WipeTowerType::Type1;
        const auto *max_nozzle_counts  = printer_cfg.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
        const bool  has_multiple_nozzle = max_nozzle_counts != nullptr &&
            std::any_of(max_nozzle_counts->values.begin(), max_nozzle_counts->values.end(),
                        [](int v) { return v > 1 && v != ConfigOptionIntsNullable::nil_value(); });
        toggle_line("filament_prime_volume", type1_tower, -1, _L("Select wipe tower Type 1 in the printer settings to use this setting."));
        toggle_line("filament_prime_volume_nc", type1_tower && has_multiple_nozzle, -1,
                    _L("Select wipe tower Type 1 on a printer whose extruder holds more than one nozzle to use this setting."));
        for (auto el : {"filament_loading_speed_start", "filament_loading_speed",
                        "filament_unloading_speed_start", "filament_unloading_speed", "filament_toolchange_delay", "filament_cooling_moves",
                        "filament_cooling_initial_speed", "filament_cooling_final_speed"})
            toggle_option(el, !is_BBL_printer, -1, bambu_printer_reason);

        bool multitool_ramming = m_config->opt_bool("filament_multitool_ramming", variant_index);
        const wxString multitool_ramming_reason = _L("Enable multitool ramming to edit this setting.");
        toggle_option("filament_multitool_ramming_volume", multitool_ramming, 256 + variant_index, multitool_ramming_reason);
        toggle_option("filament_multitool_ramming_flow", multitool_ramming, 256 + variant_index, multitool_ramming_reason);

        bool is_BBL_multi_extruder = is_BBL_printer && printer_cfg.option<ConfigOptionFloats>("nozzle_diameter")->size() > 1;
        toggle_line("long_retractions_when_ec", is_BBL_multi_extruder, 256 + variant_index,
            _L("This setting requires a Bambu Lab printer with multiple extruders."));
        toggle_line("retraction_distances_when_ec", is_BBL_multi_extruder && m_config->opt_bool("long_retractions_when_ec", variant_index), 256 + variant_index,
            _L("Use a Bambu Lab printer with multiple extruders and enable long retraction when the extruder changes."));
    }
}

void TabFilament::update()
{
    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptSLA)
        return; // ys_FIXME

    m_config_manipulation.check_filament_max_volumetric_speed(m_config);
    m_config_manipulation.check_filament_ironing_spacing(m_config);

    m_update_cnt++;

    update_description_lines();
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();

    toggle_options();

    m_update_cnt--;

    if (m_update_cnt == 0 && !m_publish_host)
        wxGetApp().mainframe->on_config_changed(m_config);
}

void TabFilament::clear_pages()
{
    Tab::clear_pages();

    m_volumetric_speed_description_line = nullptr;
	m_cooling_description_line = nullptr;

    //BBS: GUI refactor
    m_overrides_options.clear();
}

// Orca:
void TabFilament::on_value_change(const std::string& opt_key, const boost::any& value)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    // This override clamps options before calling the base, so the snapshot of the config before the
    // Tab's own handling has to be taken here or those writes would never reach the host's preset.
    PublishHandlingSnapshot snapshot(*this);
    if (wxGetApp().plater() == nullptr || m_config_manipulation.is_applying())
        return;

    const int pos = opt_key.find("#");

    if (pos > 0) {
        std::string temp_str = opt_key;
        boost::erase_head(temp_str, pos + 1);
        int orig_opt_idx = static_cast<size_t>(atoi(temp_str.c_str()));
        int opt_idx = orig_opt_idx >= 0 ? orig_opt_idx : 0;

        std::string opt_key_pure = opt_key;
        boost::erase_tail(opt_key_pure, opt_key_pure.size() - pos);

        if (opt_key_pure == "filament_retract_after_wipe" || opt_key_pure == "filament_retract_before_wipe") {
            double dvalue = boost::any_cast<double>(value);
            auto percent_value_clamp = [](double percent_value) { return std::clamp(percent_value, 0., 100.); };
            auto get_value_by_opt_key = [&](const std::string& opt_key) {
                    if (opt_key_pure == opt_key && !std::isnan(dvalue)) {
                        // Return the incoming value (if it is valid) if the opt_key equals the key of the changed option.
                        return percent_value_clamp(dvalue);
                    } else if (!m_config->option<ConfigOptionPercents>(opt_key)->is_nil(opt_idx)) {
                        // Return the overridden value if the option value for the opt_key was overridden for the given filament.
                        return percent_value_clamp(m_config->option<ConfigOptionPercents>(opt_key)->get_at(opt_idx));
                    } else {
                        // Return the value of the option value for opt_key from the printer setting if it was not overridden for the filament.
                        const auto& printer_config = m_preset_bundle->printers.get_edited_preset().config;
                        const std::string printer_opt_key = opt_key.substr(strlen("filament_"));
                        return percent_value_clamp(printer_config.option<ConfigOptionPercents>(printer_opt_key)->get_at(opt_idx));
                    }

                    return 0.;
                };

            double retract_before_wipe = get_value_by_opt_key("filament_retract_before_wipe");
            double retract_after_wipe  = get_value_by_opt_key("filament_retract_after_wipe");

            bool need_to_reload_config = false;

            if (percent_value_clamp(dvalue) != dvalue) {
                change_opt_value(*m_config, opt_key_pure, percent_value_clamp(dvalue), opt_idx);
                need_to_reload_config = true;
            }

            if (retract_after_wipe > 100. - retract_before_wipe) {
                change_opt_value(*m_config, "filament_retract_after_wipe", 100. - retract_before_wipe, opt_idx);
                need_to_reload_config = true;
            }

            if (need_to_reload_config && !m_postpone_update_ui) {
                update_dirty();
                reload_config();
                update_tab_ui();
            }
        }
    }

    Tab::on_value_change(opt_key, value);
}

wxSizer* Tab::description_line_widget(wxWindow* parent, ogStaticText* *StaticText, wxString text /*= wxEmptyString*/)
{
    *StaticText = new ogStaticText(parent, text);

//	auto font = (new wxSystemSettings)->GetFont(wxSYS_DEFAULT_GUI_FONT);
    (*StaticText)->SetFont(wxGetApp().normal_font());

    auto sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->Add(*StaticText, 1, wxEXPAND|wxALL, 0);
    return sizer;
}

void Tab::update_pages_with_multi_variant()
{
    if (!m_active_page) {
        return;
    }
    // TODO: Orca: support multi variant field
    //for (auto optgroup : m_active_page->m_optgroups) {
    //    Field *multi_variant_field = nullptr;
    //    std::string opt_key;

    //    for (const auto& opt : multi_variant_text_ctrl_options) {
    //        Field* field = optgroup->get_fieldc(opt, 0);
    //        if (field) {
    //            auto *multi_variant = dynamic_cast<MultiVariantTextCtrl *>(field);
    //            if (multi_variant) {;
    //                multi_variant_field = field;
    //                opt_key = opt;
    //            }
    //            break;
    //        }
    //    }
    //    if (multi_variant_field) {
    //        auto * multi_variant_ctrl = dynamic_cast<MultiVariantTextCtrl*>(multi_variant_field);
    //        multi_variant_ctrl->refresh_text_ctrls_layout(optgroup->ctrl_parent());
    //        if (optgroup->custom_ctrl) {
    //            optgroup->custom_ctrl->update_line_height_for_field(opt_key);
    //        }
    //    }
    //    m_page_view->GetParent()->Layout();
    //    m_parent->Layout();
    //}
    update_changed_ui();
}

bool Tab::saved_preset_is_dirty() const { return m_presets->saved_is_dirty(); }
void Tab::update_saved_preset_from_current_preset() { m_presets->update_saved_preset_from_current_preset(); }
bool Tab::current_preset_is_dirty() const { return m_presets->current_is_dirty(); }

void TabPrinter::build()
{
    m_presets = publish_presets() ? publish_presets() : &m_preset_bundle->printers;
    m_printer_technology = m_presets->get_selected_preset().printer_technology();

    // For DiffPresetDialog we use options list which is saved in Searcher class.
    // Options for the Searcher is added in the moment of pages creation.
    // So, build first of all printer pages for non-selected printer technology...
    //std::string def_preset_name = "- default " + std::string(m_printer_technology == ptSLA ? "FFF" : "SLA") + " -";
    std::string def_preset_name = "Default Printer";
    Preset *default_printer = m_presets->find_preset(def_preset_name);
    m_config = default_printer ? &default_printer->config : &m_presets->get_edited_preset().config;
    m_printer_technology == ptSLA ? build_fff() : build_sla();
    if (m_printer_technology == ptSLA)
        m_extruders_count_old = 0;// revert this value

    // ... and than for selected printer technology
    load_initial_data();
    m_printer_technology == ptSLA ? build_sla() : build_fff();
}

void TabPrinter::build_fff()
{
    if (!m_pages.empty())
        m_pages.resize(0);
    // to avoid redundant memory allocation / deallocation during extruders count changing
    m_pages.reserve(30);

    auto   *nozzle_diameter = dynamic_cast<const ConfigOptionFloats*>(m_config->option("nozzle_diameter"));
    m_initial_extruders_count = m_extruders_count = nozzle_diameter->values.size();
    m_extruder_variant_list = m_config->option<ConfigOptionStrings>("printer_extruder_variant")->values;
    // BBS
    //wxGetApp().obj_list()->update_objects_list_filament_column(m_initial_extruders_count);

    const Preset* parent_preset = m_printer_technology == ptSLA ? nullptr // just for first build, if SLA printer preset is selected
                                  : m_presets->get_selected_preset_parent();
    m_sys_extruders_count = parent_preset == nullptr ? 0 :
            static_cast<const ConfigOptionFloats*>(parent_preset->config.option("nozzle_diameter"))->values.size();

    auto page = add_options_page(L("Basic information"), "custom-gcode_object-info"); // ORCA: icon only visible on placeholders
    auto optgroup = page->new_optgroup(L("Printable space"), "param_printable_space");

        create_line_with_widget(optgroup.get(), "printable_area", "custom-svg-and-png-bed-textures_124612", [this](wxWindow* parent) {
           return 	create_bed_shape_widget(parent);
        });
        optgroup->append_single_option_line("parallel_printheads_count");
        Option option = optgroup->get_option("bed_exclude_area");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "printer_basic_information_printable_space#excluded-bed-area");

        option = optgroup->get_option("bed_exclude_volumes");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "printer_basic_information_printable_space#toolhead-collision-volumes");
        optgroup->append_single_option_line("bed_exclude_volume_mode", "printer_basic_information_printable_space#toolhead-collision-volumes");

        optgroup->append_single_option_line("printable_height", "printer_basic_information_printable_space#printable-height");
        optgroup->append_single_option_line("support_multi_bed_types", "printer_basic_information_printable_space#support-multi-bed-types");
        optgroup->append_single_option_line("best_object_pos", "printer_basic_information_printable_space#best-object-position");
        optgroup->append_single_option_line("z_offset", "printer_basic_information_printable_space#z-offset");
        optgroup->append_single_option_line("preferred_orientation", "printer_basic_information_printable_space#preferred-orientation");

        optgroup = page->new_optgroup(L("Advanced"), L"param_advanced");

        optgroup->append_single_option_line("printer_structure", "printer_basic_information_advanced#printer-structure");
        optgroup->append_single_option_line("gcode_flavor", "printer_basic_information_advanced#g-code-flavor");
        optgroup->append_single_option_line("gcode_skip_config_block", "printer_basic_information_advanced#skip-g-code-config-block");
        optgroup->append_single_option_line("pellet_modded_printer", "printer_basic_information_advanced#pellet-modded-printer");
        optgroup->append_single_option_line("bbl_use_printhost", "printer_basic_information_advanced#use-3rd-party-print-host");

        // "Printer Agent" dropdown - printer_agent is a coString; gui_type routes it to
        // PrinterAgentChoice instead of a TextCtrl. Rows and values come from the live agent
        // registry, and the value is stored as the agent-id string.
        if (wxGetApp().getAgent() != nullptr)
        {
            auto registered_printer_agents = NetworkAgentFactory::get_registered_printer_agents();
            if (!registered_printer_agents.empty())
            {
                option = optgroup->get_option("printer_agent");
                option.opt.gui_type = ConfigOptionDef::GUIType::printer_agent_select;
                option.opt.width = Field::def_width_wider();
                option.opt.tooltip = L("Select the network agent implementation for printer communication. "
                    "Available agents are registered at startup.");
                optgroup->append_single_option_line(option, "printer_basic_information_advanced#printer-agent");
            }
        }

        optgroup->append_single_option_line("use_3mf");
        optgroup->append_single_option_line("scan_first_layer" , "printer_basic_information_advanced#scan-first-layer");
        optgroup->append_single_option_line("enable_power_loss_recovery", "printer_basic_information_advanced#power-loss-recovery");
        //option  = optgroup->get_option("wrapping_exclude_area");
        //option.opt.full_width = true;
        //optgroup->append_single_option_line(option);
        optgroup->append_single_option_line("disable_m73", "printer_basic_information_advanced#disable-set-remaining-print-time");

        // Belt printer: dedicated section. Everything except the "Enable belt printing"
        // checkbox is hidden when belt_printer is off (see TabPrinter::toggle_options).
        auto belt_og = page->new_optgroup(L("Belt printer"), L"param_advanced");
        belt_og->append_single_option_line("belt_printer", "printer_basic_information_belt_printer#enable-belt-printing");
        belt_og->append_single_option_line("belt_printer_infinite_y", "printer_basic_information_belt_printer#infinite-y-axis");
        // Belt tilt: the sole mesh-side transform and the single source of truth for
        // the physical tilt (drives bed rendering and support gravity tilt too).
        // Isometric rotation, no distortion; the back-transform inverts it before the
        // machine-frame remap.  The angle is what a user checks against the machine;
        // the axis is a profile-level kinematics choice, so it is Develop-only.  They
        // are separate rows because a shared line is shown by its first option's mode.
        belt_og->append_single_option_line("belt_slice_rotation_angle", "printer_basic_information_belt_printer#tilt-angle");
        belt_og->append_single_option_line("belt_slice_rotation", "printer_basic_information_belt_printer#tilt-axis");
        belt_og->append_single_option_line("belt_support_floor_offset", "printer_basic_information_belt_printer#support-floor-z-offset");

        // Machine-frame transform: the shear (cot) + scale (1/sin) that map
        // Cartesian G-code into the printer's physical machine frame are derived
        // from the belt tilt angle.  Only the post-slice axis remap and the expert
        // decouple override are exposed here, one option per row.
        {
            auto mf = page->new_optgroup(L("Machine frame transforms"), L"param_advanced");
            mf->append_single_option_line("gcode_remap_x", "printer_basic_information_machine_frame_transforms#g-code-axis-remap");
            mf->append_single_option_line("gcode_remap_y", "printer_basic_information_machine_frame_transforms#g-code-axis-remap");
            mf->append_single_option_line("gcode_remap_z", "printer_basic_information_machine_frame_transforms#g-code-axis-remap");
            mf->append_single_option_line("belt_frame_tilt_decouple", "printer_basic_information_machine_frame_transforms#machine-frame-tilt");
            mf->append_single_option_line("belt_frame_tilt_angle", "printer_basic_information_machine_frame_transforms#machine-frame-tilt");
        }

        option = optgroup->get_option("thumbnails");
        option.opt.full_width = true;
        optgroup->append_single_option_line(option, "printer_basic_information_advanced#g-code-thumbnails");
        // optgroup->append_single_option_line("thumbnails_format");
        optgroup->m_on_change = [this](t_config_option_key opt_key, boost::any value) {
            wxTheApp->CallAfter([this, opt_key, value]() {
                if (opt_key == "thumbnails" && m_config->has("thumbnails_format")) {
                    // to backward compatibility we need to update "thumbnails_format" from new "thumbnails"
                    const std::string val = boost::any_cast<std::string>(value);
                    if (!value.empty()) {
                        auto [thumbnails_list, errors] = GCodeThumbnails::make_and_check_thumbnail_list(val);

                        if (errors != enum_bitmask<ThumbnailError>()) {
                            // TRN: The first argument is the parameter's name; the second argument is its value.
                            std::string error_str = format(_u8L("Invalid value provided for parameter %1%: %2%"), "thumbnails", val);
                            error_str += GCodeThumbnails::get_error_string(errors);
                            InfoDialog(parent(), _L("G-code flavor is switched"), from_u8(error_str)).ShowModal();
                        }

                        if (!thumbnails_list.empty()) {
                            GCodeThumbnailsFormat old_format = GCodeThumbnailsFormat(m_config->option("thumbnails_format")->getInt());
                            GCodeThumbnailsFormat new_format = thumbnails_list.begin()->first;
                            if (old_format != new_format) {
                                DynamicPrintConfig new_conf = *m_config;

                                auto* opt = m_config->option("thumbnails_format")->clone();
                                opt->setInt(int(new_format));
                                new_conf.set_key_value("thumbnails_format", opt);

                                load_config(new_conf);
                            }
                        }
                    }
                }

                update_dirty();
                on_value_change(opt_key, value);
            });
        };

        optgroup->append_single_option_line("use_relative_e_distances", "printer_basic_information_advanced#use-relative-e-distances");
        optgroup->append_single_option_line("use_firmware_retraction", "printer_basic_information_advanced#use-firmware-retraction");
        // optgroup->append_single_option_line("spaghetti_detector");
        optgroup->append_single_option_line("time_cost", "printer_basic_information_advanced#time-cost");
        optgroup->append_single_option_line("build_plate_tilt_x", "printer_basic_information_advanced#build-plate-tilt");
        optgroup->append_single_option_line("build_plate_tilt_y", "printer_basic_information_advanced#build-plate-tilt");

        optgroup = page->new_optgroup(L("Plugin Configuration"), L"param_gcode");
        optgroup->append_single_option_line("printer_plugin_config_overrides");

        optgroup  = page->new_optgroup(L("Cooling Fan"), "param_cooling_fan");
        Line line = Line{ L("Fan speed-up time"), optgroup->get_option("fan_speedup_time").opt.tooltip };
        line.label_path = "printer_basic_information_cooling_fan#fan-speed-up-time";
        line.append_option(optgroup->get_option("fan_speedup_time"));
        line.append_option(optgroup->get_option("fan_speedup_overhangs"));
        optgroup->append_line(line);
        optgroup->append_single_option_line("fan_kickstart", "printer_basic_information_cooling_fan#fan-kick-start-time");
        // ORCA: PWM floor for fans that won't spool at low duty cycles.
        optgroup->append_single_option_line("part_cooling_fan_min_pwm", "printer_basic_information_cooling_fan#minimum-non-zero-part-cooling-fan-speed");

        optgroup = page->new_optgroup(L("Extruder Clearance"), "param_extruder_clearance");
        optgroup->append_single_option_line("extruder_clearance_radius", "printer_basic_information_extruder_clearance#radius");
        optgroup->append_single_option_line("extruder_clearance_dist_to_rod", "printer_basic_information_extruder_clearance#distance-to-rod");
        optgroup->append_single_option_line("extruder_clearance_height_to_rod", "printer_basic_information_extruder_clearance#height-to-rod");
        optgroup->append_single_option_line("extruder_clearance_height_to_lid", "printer_basic_information_extruder_clearance#height-to-lid");

        optgroup = page->new_optgroup(L("Adaptive bed mesh"), "param_adaptive_mesh");
        optgroup->append_single_option_line("bed_mesh_min", "printer_basic_information_adaptive_bed_mesh#bed-mesh");
        optgroup->append_single_option_line("bed_mesh_max", "printer_basic_information_adaptive_bed_mesh#bed-mesh");
        optgroup->append_single_option_line("bed_mesh_probe_distance", "printer_basic_information_adaptive_bed_mesh#probe-point-distance");
        optgroup->append_single_option_line("adaptive_bed_mesh_margin", "printer_basic_information_adaptive_bed_mesh#mesh-margin");

        optgroup = page->new_optgroup(L("Accessory"), "param_accessory");
        optgroup->append_single_option_line("nozzle_hrc", "printer_basic_information_accessory#nozzle-hrc");
        optgroup->append_single_option_line("auxiliary_fan", "printer_basic_information_accessory#auxiliary-part-cooling-fan");
        optgroup->append_single_option_line("fan_direction");
        optgroup->append_single_option_line("support_chamber_temp_control", "printer_basic_information_accessory#support-controlling-chamber-temperature");
        optgroup->append_single_option_line("support_air_filtration", "printer_basic_information_accessory#support-air-filtration");
        optgroup->append_single_option_line("cooling_filter_enabled");

        auto edit_custom_gcode_fn = [this](const t_config_option_key& opt_key) { edit_custom_gcode(opt_key); };

    const int gcode_field_height = 15; // 150
    const int notes_field_height = 25; // 250
    page = add_options_page(L("Machine G-code"), "custom-gcode_gcode"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("File header G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("file_start_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = 8;
        optgroup->append_single_option_line(option);

        optgroup = page->new_optgroup(L("Machine start G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("machine_start_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#machine-start-g-code");

        optgroup = page->new_optgroup(L("Machine end G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("machine_end_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#machine-end-g-code");

        optgroup              = page->new_optgroup(L("Printing by object G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, optgroup](const t_config_option_key &opt_key, const boost::any &value) {
            validate_custom_gcode_cb(this, optgroup, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option                = optgroup->get_option("printing_by_object_gcode");
        option.opt.full_width = true;
        option.opt.is_code    = true;
        option.opt.height     = gcode_field_height; // 150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#printing-by-object-g-code");


        optgroup = page->new_optgroup(L("Before layer change G-code"),"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("before_layer_change_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#before-layer-change-g-code");

        optgroup = page->new_optgroup(L("Layer change G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("layer_change_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#layer-change-g-code");

        optgroup = page->new_optgroup(L("Timelapse G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("time_lapse_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#timelapse-g-code");

        optgroup              = page->new_optgroup(L("Clumping Detection G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, optgroup](const t_config_option_key &opt_key, const boost::any &value) {
            validate_custom_gcode_cb(this, optgroup, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option                = optgroup->get_option("wrapping_detection_gcode");
        option.opt.full_width = true;
        option.opt.is_code    = true;
        option.opt.height     = gcode_field_height; // 150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#clumping-detection-g-code");

        optgroup = page->new_optgroup(L("Change filament G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("change_filament_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#change-filament-g-code");

        optgroup = page->new_optgroup(L("Change extrusion role G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key &opt_key, const boost::any &value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("change_extrusion_role_gcode");
        option.opt.full_width = true;
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#change-extrusion-role-g-code");

        optgroup = page->new_optgroup(L("Pause G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("machine_pause_gcode");
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#pause-g-code");

        optgroup = page->new_optgroup(L("Template Custom G-code"), L"param_gcode", 0);
        optgroup->m_on_change = [this, &optgroup_title = optgroup->title](const t_config_option_key& opt_key, const boost::any& value) {
            validate_custom_gcode_cb(this, optgroup_title, opt_key, value);
        };
        optgroup->edit_custom_gcode = edit_custom_gcode_fn;
        option = optgroup->get_option("template_custom_gcode");
        option.opt.is_code = true;
        option.opt.height = gcode_field_height;//150;
        optgroup->append_single_option_line(option, "printer_machine_gcode#template-custom-g-code");

    page = add_options_page(L("Notes"), "custom-gcode_note"); // ORCA: icon only visible on placeholders
        optgroup = page->new_optgroup(L("Notes"), "note", 0);
        option = optgroup->get_option("printer_notes");
        option.opt.full_width = true;
        option.opt.height = notes_field_height;//250;
        optgroup->append_single_option_line(option);
#if 0
    //page = add_options_page(L("Dependencies"), "advanced");
    //    optgroup = page->new_optgroup(L("Profile dependencies"));

    //    build_preset_description_line(optgroup.get());
#endif
    build_unregular_pages(true);
}

void TabPrinter::build_sla()
{
    //if (!m_pages.empty())
    //    m_pages.resize(0);
    //auto page = add_options_page(L("General"), "printer");
    //auto optgroup = page->new_optgroup(L("Size and coordinates"));

    //create_line_with_widget(optgroup.get(), "printable_area", "custom-svg-and-png-bed-textures_124612", [this](wxWindow* parent) {
    //    return 	create_bed_shape_widget(parent);
    //});
    //optgroup->append_single_option_line("printable_height");

    //optgroup = page->new_optgroup(L("Display"));
    //optgroup->append_single_option_line("display_width");
    //optgroup->append_single_option_line("display_height");

    //auto option = optgroup->get_option("display_pixels_x");
    //Line line = { option.opt.full_label, "" };
    //line.append_option(option);
    //line.append_option(optgroup->get_option("display_pixels_y"));
    //optgroup->append_line(line);
    //optgroup->append_single_option_line("display_orientation");

    //// FIXME: This should be on one line in the UI
    //optgroup->append_single_option_line("display_mirror_x");
    //optgroup->append_single_option_line("display_mirror_y");

    //optgroup = page->new_optgroup(L("Tilt"));
    //line = { L("Tilt time"), "" };
    //line.append_option(optgroup->get_option("fast_tilt_time"));
    //line.append_option(optgroup->get_option("slow_tilt_time"));
    //optgroup->append_line(line);
    //optgroup->append_single_option_line("area_fill");

    //optgroup = page->new_optgroup(L("Corrections"));
    //line = Line{ m_config->def()->get("relative_correction")->full_label, "" };
    //for (auto& axis : { "X", "Y", "Z" }) {
    //    auto opt = optgroup->get_option(std::string("relative_correction_") + char(std::tolower(axis[0])));
    //    opt.opt.label = axis;
    //    line.append_option(opt);
    //}
    //optgroup->append_line(line);
    //optgroup->append_single_option_line("absolute_correction");
    //optgroup->append_single_option_line("elefant_foot_compensation");
    //optgroup->append_single_option_line("elefant_foot_min_width");
    //optgroup->append_single_option_line("gamma_correction");
    //
    //optgroup = page->new_optgroup(L("Exposure"));
    //optgroup->append_single_option_line("min_exposure_time");
    //optgroup->append_single_option_line("max_exposure_time");
    //optgroup->append_single_option_line("min_initial_exposure_time");
    //optgroup->append_single_option_line("max_initial_exposure_time");

    //page = add_options_page(L("Dependencies"), "wrench.png");
    //optgroup = page->new_optgroup(L("Profile dependencies"));

    //build_preset_description_line(optgroup.get());
}

void TabPrinter::extruders_count_changed(size_t extruders_count)
{
    bool is_count_changed = false;
    if (m_extruders_count != extruders_count) {
        m_extruders_count = extruders_count;
        m_preset_bundle->on_extruders_count_changed(extruders_count);
        add_selected_process_columns_for_new_tools(*m_preset_bundle);
        is_count_changed = true;

        wxGetApp().plater()->get_partplate_list().on_extruder_count_changed((int)m_extruders_count);
    }
    // Orca: support multi tool
    else if (m_extruders_count == 1 &&
             m_preset_bundle->project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values.size()>1)
        m_preset_bundle->update_multi_material_filament_presets();

    /* This function should be call in any case because of correct updating/rebuilding
     * of unregular pages of a Printer Settings
     */
    build_unregular_pages();

    if (is_count_changed) {
        on_value_change("extruders_count", extruders_count);
        // BBS
        //wxGetApp().obj_list()->update_objects_list_filament_column(extruders_count);
    }
}

void TabPrinter::change_extruders_count(size_t extruders_count)
{
    const size_t old_extruders_count = m_extruders_count;
    extruders_count_changed(extruders_count);
    init_options_list(); // m_options_list should be updated before UI updating
    update_dirty();
    // Orca: the variant switches (here, Process in the sidebar, ...) list one option per extruder.
    if (m_extruders_count != old_extruders_count)
        update_all_extruder_variants();
}

void TabPrinter::append_option_line(ConfigOptionsGroupShp optgroup, const std::string opt_key, const std::string& label_path)
{
    auto option = optgroup->get_option(opt_key, 0);
    auto line = Line{ option.opt.full_label, "" };
    line.label_path = label_path;
    line.append_option(option);
    if (m_printer_technology == ptSLA) // just for first build, if SLA printer preset is selected
        line.append_option(optgroup->get_option(opt_key, 1));
    optgroup->append_line(line);
}

PageShp TabPrinter::build_kinematics_page()
{
    auto page = add_options_page(L("Motion ability"), "custom-gcode_motion", true); // ORCA: icon only visible on placeholders

    auto optgroup = page->new_optgroup(L("Advanced"), "param_advanced");
    optgroup->append_single_option_line("emit_machine_limits_to_gcode", "printer_motion_ability#emit-limits-to-g-code");

    // resonance avoidance ported over from qidi slicer
    optgroup = page->new_optgroup(L("Resonance Compensation"), "param_resonance_avoidance");
    optgroup->append_single_option_line("resonance_avoidance", "printer_motion_ability#resonance-avoidance");
    // Resonance‑avoidance speed inputs
    {
        Line resonance_line = {L("Resonance Avoidance Speed"), L""};
        resonance_line.label_path = "printer_motion_ability#resonance-avoidance";
        resonance_line.append_option(optgroup->get_option("min_resonance_avoidance_speed"));
        resonance_line.append_option(optgroup->get_option("max_resonance_avoidance_speed"));
        optgroup->append_line(resonance_line);
    }
    optgroup->append_single_option_line("input_shaping_emit", "printer_motion_ability#input-shaping");
    optgroup->append_single_option_line("input_shaping_type", "printer_motion_ability#input-shaping-type");
    {
        Line freq_line = {L("Frequency"), L("The frequency of the anti-vibration signal will correspond to the natural frequency of the frame.")};
        freq_line.label_path = "printer_motion_ability#input-shaping";
        freq_line.append_option(optgroup->get_option("input_shaping_freq_x"));
        freq_line.append_option(optgroup->get_option("input_shaping_freq_y"));
        optgroup->append_line(freq_line);
    }
    {
        Line damping_line = {L("Damping"), L("Damping ratio for the input shaping filter.")};
        damping_line.label_path = "printer_motion_ability#input-shaping";
        damping_line.append_option(optgroup->get_option("input_shaping_damp_x"));
        damping_line.append_option(optgroup->get_option("input_shaping_damp_y"));
        optgroup->append_line(damping_line);
    }

    const std::vector<std::string> speed_axes{
        "machine_max_speed_x",
        "machine_max_speed_y",
        "machine_max_speed_z",
        "machine_max_speed_e"
    };
    optgroup = page->new_optgroup(L("Speed limitation"), "param_speed");
        for (const std::string &speed_axis : speed_axes)	{
            append_option_line(optgroup, speed_axis, "printer_motion_ability#speed-limitation");
        }

    const std::vector<std::string> axes{ "x", "y", "z", "e" };
    optgroup = page->new_optgroup(L("Acceleration limitation"), "param_acceleration");
        for (const std::string &axis : axes)	{
            append_option_line(optgroup, "machine_max_acceleration_" + axis, "printer_motion_ability#acceleration-limitation");
        }
        append_option_line(optgroup, "machine_max_acceleration_extruding", "printer_motion_ability#acceleration-limitation");
        append_option_line(optgroup, "machine_max_acceleration_retracting", "printer_motion_ability#acceleration-limitation");
        append_option_line(optgroup, "machine_max_acceleration_travel", "printer_motion_ability#acceleration-limitation");

        optgroup = page->new_optgroup(L("Jerk limitation"), "param_jerk");
        // machine max junction deviation
        append_option_line(optgroup, "machine_max_junction_deviation", "printer_motion_ability#maximum-junction-deviation");
        for (const std::string &axis : axes)	{
            append_option_line(optgroup, "machine_max_jerk_" + axis, "printer_motion_ability#maximum-jerk");
        }

    //optgroup = page->new_optgroup(L("Minimum feedrates"));
    //    append_option_line(optgroup, "machine_min_extruding_rate");
    //    append_option_line(optgroup, "machine_min_travel_rate");

    return page;
}

/* Previous name build_extruder_pages().
 *
 * This function was renamed because of now it implements not just an extruder pages building,
 * but "Motion ability" and "Single extruder MM setup" too
 * (These pages can changes according to the another values of a current preset)
 * */
// Grid shape for the IMEX modes editor, for the three sites that build or resize the control:
// build_unregular_pages(), reload_config() and update_fff(). They must read these keys the way
// compute_imex_zone_layout() does, so this goes through the shared accessors rather than
// opt_int(), which does not throw on an absent key -- it dereferences the null that
// option<ConfigOptionInt>() returns (Config.hpp:2991), where every other reader falls back.
static void imex_grid_shape(const DynamicPrintConfig* cfg, int& n_cols, int& n_rows, int& layout)
{
    n_cols = std::max(1, imex_cfg_int(*cfg, "imex_tools_per_gantry"));
    n_rows = std::max(1, imex_cfg_int(*cfg, "imex_gantry_count"));
    layout = IMEXModesCtrl::parse_layout(imex_cfg_enum<ImexToolLayout>(*cfg, "imex_tool_layout"));
}

void TabPrinter::build_unregular_pages(bool from_initial_build/* = false*/)
{
    size_t		n_before_extruders = 2;			//	Count of pages before Extruder pages
    auto        flavor = m_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor")->value;
    bool		is_marlin_flavor = (flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware || flavor == gcfKlipper || flavor == gcfRepRapFirmware || flavor == gcfRepetier);

    /* ! Freeze/Thaw in this function is needed to avoid call OnPaint() for erased pages
     * and be cause of application crash, when try to change Preset in moment,
     * when one of unregular pages is selected.
     *  */
    Freeze();

    // Add/delete Kinematics page according to is_marlin_flavor
    size_t existed_page = 0;
    for (size_t i = n_before_extruders; i < m_pages.size(); ++i) // first make sure it's not there already
        if (m_pages[i]->title().find(L("Motion ability")) != std::string::npos) {
            existed_page = i;
            break;
        }

    if (existed_page < n_before_extruders && (is_marlin_flavor || from_initial_build)) {
        auto page = build_kinematics_page();
        if (from_initial_build && !is_marlin_flavor)
            page->clear();
        else
            m_pages.insert(m_pages.begin() + n_before_extruders, page);
    }

if (is_marlin_flavor)
    n_before_extruders++;
    size_t		n_after_single_extruder_MM = 2; //	Count of pages after single_extruder_multi_material page

    if (from_initial_build) {
        // create a page, but pretend it's an extruder page, so we can add it to m_pages ourselves
        auto page     = add_options_page(L("Multimaterial"), "custom-gcode_multi_material", true); // ORCA: icon only visible on placeholders
        auto optgroup = page->new_optgroup(L("Single extruder multi-material setup"), "param_multi_material");
        optgroup->append_single_option_line("single_extruder_multi_material", "printer_multimaterial_setup#single-extruder-multi-material");
        ConfigOptionDef def;
        def.type    = coInt, def.set_default_value(new ConfigOptionInt((int) m_extruders_count));
        def.label   = L("Extruders");
        def.tooltip = L("Number of extruders of the printer.");
        def.min     = 1;
        def.max     = MAXIMUM_EXTRUDER_NUMBER;
        def.mode    = comAdvanced;
        Option option(def, "extruders_count");
        optgroup->append_single_option_line(option, "printer_multimaterial_setup#extruders");

        // Orca: rebuild missed extruder pages
        optgroup->m_on_change = [this, optgroup_wk = ConfigOptionsGroupWkp(optgroup)](t_config_option_key opt_key, boost::any value) {
            auto optgroup_sh = optgroup_wk.lock();
            if (!optgroup_sh)
                return;

            // optgroup->get_value() return int for def.type == coInt,
            // Thus, there should be boost::any_cast<int> !
            // Otherwise, boost::any_cast<size_t> causes an "unhandled unknown exception"
            const auto v = optgroup_sh->get_value("extruders_count");
            if (v.empty()) return;
            size_t extruders_count = size_t(boost::any_cast<int>(v));
            wxTheApp->CallAfter([this, opt_key, value, extruders_count]() {
                if (opt_key == "extruders_count" || opt_key == "single_extruder_multi_material") {
                    change_extruders_count(extruders_count);
                    if (opt_key == "single_extruder_multi_material") { // the single_extruder_multimaterial was added to force pages
                        on_value_change(opt_key, value);                      // rebuild - let's make sure the on_value_change is not skipped

                        if (boost::any_cast<bool>(value) && m_extruders_count > 1) {
                            SuppressBackgroundProcessingUpdate sbpu;

// Orca: we use a different logic here. If SEMM is enabled, we set extruder count to 1.
#if 1
                            extruders_count_changed(1);
                            update_all_extruder_variants();
#else

                            std::vector<double> nozzle_diameters =
                                static_cast<const ConfigOptionFloats*>(m_config->option("nozzle_diameter"))->values;
                            const double frst_diam = nozzle_diameters[0];

                            for (auto cur_diam : nozzle_diameters) {
                                // if value is differs from first nozzle diameter value
                                if (fabs(cur_diam - frst_diam) > EPSILON) {
                                    const wxString msg_text = _(
                                        L("Single Extruder Multi Material is selected, "
                                          "and all extruders must have the same diameter.\n"
                                          "Do you want to change the diameter for all extruders to first extruder nozzle diameter value?"));
                                    MessageDialog dialog(parent(), msg_text, _(L("Nozzle diameter")), wxICON_WARNING | wxYES_NO);

                                    DynamicPrintConfig new_conf = *m_config;
                                    if (dialog.ShowModal() == wxID_YES) {
                                        for (size_t i = 1; i < nozzle_diameters.size(); i++)
                                            nozzle_diameters[i] = frst_diam;

                                        new_conf.set_key_value("nozzle_diameter", new ConfigOptionFloats(nozzle_diameters));
                                    } else
                                        new_conf.set_key_value("single_extruder_multi_material", new ConfigOptionBool(false));

                                    load_config(new_conf);
                                    break;
                                }
                            }
#endif
                        }

                        m_preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
                        // Upadte related comboboxes on Sidebar and Tabs
                        Sidebar& sidebar = wxGetApp().plater()->sidebar();
                        for (const Preset::Type& type : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT}) {
                            sidebar.update_presets(type);
                            wxGetApp().get_tab(type)->update_tab_ui();
                        }
                    }
                }
                else {
                    update_dirty();
                    on_value_change(opt_key, value);
                }
            });
        };
        optgroup->append_single_option_line("manual_filament_change", "printer_multimaterial_setup#manual-filament-change");
        optgroup->append_single_option_line("bed_temperature_formula", "printer_basic_information_advanced#bed-temperature-type");

        optgroup = page->new_optgroup(L("Wipe tower"), "param_tower");
        optgroup->append_single_option_line("wipe_tower_type", "printer_multimaterial_wipe_tower");
        optgroup->append_single_option_line("purge_in_prime_tower", "printer_multimaterial_wipe_tower#purge-in-prime-tower");
        optgroup->append_single_option_line("enable_filament_ramming", "printer_multimaterial_wipe_tower#enable-filament-ramming");
        optgroup->append_single_option_line("tool_change_on_wipe_tower", "printer_multimaterial_wipe_tower#tool-change-on-wipe-tower");
        optgroup->append_single_option_line("wait_for_temp_on_wipe_tower", "printer_multimaterial_wipe_tower#wait-for-temperature-on-wipe-tower");

        // Orca-Belt: belt printers replace the classic wipe tower with an
        // auto-generated purge prism; this is its enable (gated to belt printers
        // in toggle_options()).
        optgroup = page->new_optgroup(L("Belt purge tower"), "param_tower");
        optgroup->append_single_option_line("enable_belt_purge_tower", "printer_multimaterial_wipe_tower#belt-purge-tower");


        optgroup = page->new_optgroup(L("Single extruder multi-material parameters"), "param_settings");
        optgroup->append_single_option_line("cooling_tube_retraction", "printer_multimaterial_semm_parameters#cooling-tube-position");
        optgroup->append_single_option_line("cooling_tube_length", "printer_multimaterial_semm_parameters#cooling-tube-length");
        optgroup->append_single_option_line("parking_pos_retraction", "printer_multimaterial_semm_parameters#filament-parking-position");
        optgroup->append_single_option_line("extra_loading_move", "printer_multimaterial_semm_parameters#extra-loading-distance");
        optgroup->append_single_option_line("high_current_on_filament_swap", "printer_multimaterial_semm_parameters#high-extruder-current-on-filament-swap");

        optgroup = page->new_optgroup(L("Advanced"), L"param_advanced");
        optgroup->append_single_option_line("machine_load_filament_time", "printer_multimaterial_advanced#filament-load-time");
        optgroup->append_single_option_line("machine_unload_filament_time", "printer_multimaterial_advanced#filament-unload-time");
        optgroup->append_single_option_line("machine_tool_change_time", "printer_multimaterial_advanced#tool-change-time");

        // IDEX/IQEX (IMEX) parallel printing configuration
        optgroup = page->new_optgroup(L("IDEX/IQEX Configuration"), L"param_advanced");
        optgroup->append_single_option_line("is_imex", "printer_multimaterial_idex_iqex#idexiqex-printer");
        optgroup->append_single_option_line("imex_firmware_managed_zones", "printer_multimaterial_idex_iqex#firmware-managed-zones");
        optgroup->append_single_option_line("imex_gantry_count", "printer_multimaterial_idex_iqex#gantry-count");
        optgroup->append_single_option_line("imex_tools_per_gantry", "printer_multimaterial_idex_iqex#tools-per-gantry");
        optgroup->append_single_option_line("imex_tool_layout", "printer_multimaterial_idex_iqex#tool-1-position");
        optgroup->append_single_option_line("imex_nozzle_clearance_x", "printer_multimaterial_idex_iqex#nozzle-clearance-x");
        optgroup->append_single_option_line("imex_nozzle_clearance_y", "printer_multimaterial_idex_iqex#nozzle-clearance-y");
        optgroup->append_single_option_line("imex_carriage_margin", "printer_multimaterial_idex_iqex#safety-margin");
        {
            // Toggle for pre-slice IMEX safety warnings (stored in app_config, not printer profile).
            // We avoid full_width=1 here because that path uses different sizer math from the
            // rest of the optgroup — it left-pads with 15px instead of aligning to the label
            // column, which made this row look out-of-place vs. the option lines above. Instead
            // we register a placeholder Option so option_set.front() (the empty-vector access
            // that crashes Windows release builds) is satisfied, and let the standard line path
            // render the label + custom widget with the same column geometry as everything else.
            // No Field is built for the placeholder because line.widget != nullptr causes
            // activate_line to return early before build_field.
            ConfigOptionDef placeholder_def;
            placeholder_def.label   = L("Pre-slice warnings");
            placeholder_def.mode    = comAdvanced;
            placeholder_def.tooltip = L("Show a warning dialog before slicing if IDEX/IQEX parallel mode "
                                        "concerns are detected (bed temperature conflicts, filament type "
                                        "mismatches, multi-material conflicts). Can be suppressed from the "
                                        "dialog itself. Re-enable here if suppressed accidentally.");
            auto line = Line{ placeholder_def.label, placeholder_def.tooltip };
            line.label_path = "printer_multimaterial_idex_iqex#pre-slice-warnings";
            line.append_option(Option{ placeholder_def, "imex_pre_slice_warnings" });
            line.widget = [](wxWindow* parent) -> wxSizer* {
                auto* cb = new ::CheckBox(parent);
                const bool enabled = wxGetApp().app_config->get("imex_pre_slice_warnings") != "false";
                cb->SetValue(enabled);
                cb->Bind(wxEVT_TOGGLEBUTTON, [cb](wxCommandEvent& e) {
                    wxGetApp().app_config->set("imex_pre_slice_warnings", cb->GetValue() ? "true" : "false");
                    e.Skip(); // CheckBox's own handler redraws the tick
                });
                auto* s = new wxBoxSizer(wxHORIZONTAL);
                s->Add(cb, 0, wxALIGN_CENTER_VERTICAL);
                return s;
            };
            optgroup->append_line(line);
        }
        optgroup->append_single_option_line("imex_viz_theme", "printer_multimaterial_idex_iqex#visualization-theme");
        {
            // In the configuration group rather than a group of its own: a full-width widget line
            // records no mode, so a group holding only this line would show in every mode.
            auto line = Line{ L("Modes"), "" };
            line.full_width = 1;
            line.widget = [this](wxWindow* parent) -> wxSizer* {
                int n_cols = 0, n_rows = 0, layout = 0;
                imex_grid_shape(m_config, n_cols, n_rows, layout);
                m_imex_modes_ctrl = new IMEXModesCtrl(parent, n_cols, n_rows, layout);
                // Lazy lookup pointing at the *saved* state of the currently-selected
                // preset (not the parent). Per-row reset means "discard in-session
                // edits to this row" — matches the page-level reset semantic and works
                // on any preset, including ones whose parent has no IMEX modes at all.
                m_imex_modes_ctrl->set_parent_config_lookup([this]() -> const DynamicPrintConfig* {
                    return m_presets ? &m_presets->get_selected_preset().config : nullptr;
                });
                m_imex_modes_ctrl->load_from_config(*m_config);
                m_imex_modes_ctrl->on_change = [this]() {
                    auto [names, tools, gcodes] = m_imex_modes_ctrl->get_mode_data();
                    m_config->set_key_value("imex_mode_names",        new ConfigOptionStrings(names));
                    m_config->set_key_value("imex_mode_active_tools", new ConfigOptionStrings(tools));
                    m_config->set_key_value("imex_mode_gcodes",       new ConfigOptionStrings(gcodes));
                    update_dirty();
                    on_value_change("imex_mode_names", std::string(""));
                };
                // A plate stores its IMEX mode as the mode's *name*, resolved against this
                // table at slice time, so deleting a row strands every plate that was using
                // it. Those plates print as Primary either way -- GCode.cpp falls back when
                // the name resolves to no row -- but until they are reset they keep claiming
                // a mode that no longer exists: the plate button still shows the old label,
                // the mode is written back out to the 3MF, and re-adding a different mode at
                // the same position would not revive it. Resetting them here is what makes
                // "deleting a mode resets the plates using it to Primary" true.
                //
                // Deletion only. Renaming is deliberately not funnelled through here: the
                // name field notifies on every keystroke, so an in-progress rename would
                // orphan and reset the plate on the first character typed.
                //
                // Because of that, a row can be renamed and only then deleted, and the plate
                // is still holding the name it was set from. The control therefore reports
                // every name the deleted row was known by -- its build-time name and its name
                // at delete time -- already filtered of anything a surviving row still
                // carries, so matching any of them is safe.
                m_imex_modes_ctrl->on_mode_removed = [](const std::vector<std::string>& removed_modes) {
                    Plater* plater = wxGetApp().plater();
                    if (!plater || removed_modes.empty())
                        return;
                    PartPlateList&          plates = plater->get_partplate_list();
                    std::vector<PartPlate*> affected;
                    for (int i = 0; i < plates.get_plate_count(); ++i) {
                        PartPlate* plate = plates.get_plate(i);
                        if (!plate)
                            continue;
                        const std::string mode = plate->get_imex_mode();
                        if (mode.empty() || mode == kImexPrimaryMode)
                            continue;
                        if (std::find(removed_modes.begin(), removed_modes.end(), mode) != removed_modes.end())
                            affected.push_back(plate);
                    }
                    if (affected.empty())
                        return;
                    // One snapshot for the whole batch, so a single undo restores every plate.
                    // Same sequence the plate's own mode button runs (Plater::select_plate_by_hover_id,
                    // PLATE_IMEX_MODE_ID) -- reset_imex_mode() already invalidates each plate's
                    // slice result and its zone / ghost caches.
                    plater->take_snapshot("reset imex mode");
                    for (PartPlate* plate : affected)
                        plate->reset_imex_mode();
                    plater->update_project_dirty_from_presets();
                    plater->set_plater_dirty(true);
                    plater->update();
                };
                auto* sizer = new wxBoxSizer(wxHORIZONTAL);
                // Align the left edge with the option-line labels above. A full-width line's
                // widget is inset by 15 (OptionsGroup::activate_line), while an ordinary line's
                // custom control is inset by 10 and then paints its label further in again, so
                // the two do not line up without this. One number, tuned against the settings
                // page. Unscaled on purpose: the 15 and 10 it compensates for are raw pixels too,
                // so a DIP-scaled correction here would drift apart from them on a HiDPI display.
                sizer->Add(m_imex_modes_ctrl, 1, wxEXPAND | wxLEFT, 8);
                return sizer;
            };
            optgroup->append_line(line);
        }

        m_pages.insert(m_pages.end() - n_after_single_extruder_MM, page);
    }

    // Orca: a single "Extruder" page serves all extruders. Its controls are created once for extruder 0;
    // switch_excluder() re-targets them to the extruder selected on the variant switch (m_extruder_switch),
    // which the printer tab shows on this page too.
    if (extruder_page() == nullptr && m_extruders_count > 0) {
        const size_t extruder_idx = 0;
        auto page = add_options_page(L("Extruder"), "custom-gcode_extruder", true); // ORCA: icon only visible on placeholders
        m_pages.insert(m_pages.begin() + n_before_extruders, page);

        auto optgroup = page->new_optgroup(L("Basic information"), L"param_information", -1, true);
            optgroup->append_single_option_line("nozzle_diameter", "printer_extruder_basic_information#nozzle-diameter", extruder_idx);
            optgroup->append_single_option_line("nozzle_type", "printer_basic_information_accessory#nozzle-type", extruder_idx);
            //optgroup->append_single_option_line("nozzle_volume_type", "", extruder_idx);

            optgroup->append_single_option_line("nozzle_volume", "printer_extruder_basic_information#nozzle-volume", extruder_idx);
            optgroup->append_single_option_line("extruder_printable_height", "printer_extruder_basic_information#extruder-layer-height-limits", extruder_idx);
            Option option         = optgroup->get_option("extruder_printable_area", extruder_idx);
            option.opt.full_width = true;
            optgroup->append_single_option_line(option, "printer_extruder_basic_information#extruder-printable-area");

            Option exclusion_option = optgroup->get_option("extruder_bed_exclude_volumes", extruder_idx);
            exclusion_option.opt.full_width = true;
            optgroup->append_single_option_line(exclusion_option, "printer_basic_information_printable_space#toolhead-collision-volumes");

            optgroup->m_on_change = [this](const t_config_option_key& opt_key, boost::any value)
            {
                // The page edits the extruder selected on the variant switch.
                const size_t extruder_idx = size_t(get_current_active_extruder());
                bool is_SEMM = m_config->opt_bool("single_extruder_multi_material");
                bool independent_nozzles = m_preset_bundle && m_preset_bundle->is_bbl_vendor() && m_extruders_count > 1;
                if (is_SEMM && m_extruders_count > 1 && !independent_nozzles && boost::starts_with(opt_key, "nozzle_diameter"))
                {
                    SuppressBackgroundProcessingUpdate sbpu;
                    const double new_nd = boost::any_cast<double>(value);
                    std::vector<double> nozzle_diameters = static_cast<const ConfigOptionFloats*>(m_config->option("nozzle_diameter"))->values;

                    // if value was changed
                    if (fabs(nozzle_diameters[extruder_idx == 0 ? 1 : 0] - new_nd) > EPSILON)
                    {
                        const wxString msg_text = _(L("This is a single extruder multi-material printer, diameters of all extruders "
                            "will be set to the new value. Do you want to proceed?"));
                        //wxMessageDialog dialog(parent(), msg_text, _(L("Nozzle diameter")), wxICON_WARNING | wxYES_NO);
                        MessageDialog dialog(parent(), msg_text, _(L("Nozzle diameter")), wxICON_WARNING | wxYES_NO);

                        DynamicPrintConfig new_conf = *m_config;
                        if (dialog.ShowModal() == wxID_YES) {
                            for (size_t i = 0; i < nozzle_diameters.size(); i++) {
                                if (i == extruder_idx)
                                    continue;
                                nozzle_diameters[i] = new_nd;
                            }
                        }
                        else
                            nozzle_diameters[extruder_idx] = nozzle_diameters[extruder_idx == 0 ? 1 : 0];

                        new_conf.set_key_value("nozzle_diameter", new ConfigOptionFloats(nozzle_diameters));
                        load_config(new_conf);
                    }
                }

                update_dirty();
                on_value_change(opt_key, value);
                update();
            };

            optgroup = page->new_optgroup(L("Layer height limits"), L"param_layer_height");
            optgroup->append_single_option_line("min_layer_height", "printer_extruder_basic_information#extruder-layer-height-limits", extruder_idx);
            optgroup->append_single_option_line("max_layer_height", "printer_extruder_basic_information#extruder-layer-height-limits", extruder_idx);

            optgroup = page->new_optgroup(L("Position"), L"param_position");
            optgroup->append_single_option_line("extruder_offset", "printer_extruder_basic_information#extruder-offset-position", extruder_idx);

            //BBS: don't show retract related config menu in machine page
            // These optgroups are built from publishable_printer_retraction/z_hop_options() so the
            // published-3MF printer allowlist (their union in libslic3r/PublishSettings.hpp) can
            // never drift from what the machine page actually shows.
            optgroup = page->new_optgroup(L("Retraction"), L"param_retraction");
            for (const PublishablePrinterOption& opt : publishable_printer_retraction_options())
                optgroup->append_single_option_line(opt.key, opt.icon, extruder_idx);

            optgroup = page->new_optgroup(L("Z-Hop"), L"param_extruder_lift_enforcement");
            for (const PublishablePrinterOption& opt : publishable_printer_z_hop_options())
                optgroup->append_single_option_line(opt.key, opt.icon, extruder_idx);

            optgroup = page->new_optgroup(L("Retraction when switching material"), L"param_retraction_material_change");
            optgroup->append_single_option_line("retract_length_toolchange", "printer_extruder_retraction#retraction-when-switching-materials", extruder_idx);
            optgroup->append_single_option_line("retract_restart_extra_toolchange", "printer_extruder_retraction#retraction-when-switching-materials", extruder_idx);
            // do not display this params now
            optgroup->append_single_option_line("long_retractions_when_cut", "printer_extruder_retraction#long-retraction-when-cut-beta", extruder_idx);
            optgroup->append_single_option_line("retraction_distances_when_cut", "printer_extruder_retraction#long-retraction-when-cut-beta", extruder_idx);
#if 0
            //optgroup = page->new_optgroup(L("Preview"), -1, true);

            //auto reset_to_filament_color = [this, extruder_idx](wxWindow* parent) {
            //    m_reset_to_filament_color = new ScalableButton(parent, wxID_ANY, "undo", _L("Reset to Filament Color"),
            //                                                   wxDefaultSize, wxDefaultPosition, wxBU_LEFT | wxBU_EXACTFIT, true);
            //    ScalableButton* btn = m_reset_to_filament_color;
            //    btn->SetFont(Slic3r::GUI::wxGetApp().normal_font());
            //    btn->SetSize(btn->GetBestSize());
            //    auto sizer = new wxBoxSizer(wxHORIZONTAL);
            //    sizer->Add(btn);

            //    btn->Bind(wxEVT_BUTTON, [this, extruder_idx](wxCommandEvent& e)
            //    {
            //        std::vector<std::string> colors = static_cast<const ConfigOptionStrings*>(m_config->option("extruder_colour"))->values;
            //        colors[extruder_idx] = "";

            //        DynamicPrintConfig new_conf = *m_config;
            //        new_conf.set_key_value("extruder_colour", new ConfigOptionStrings(colors));
            //        load_config(new_conf);

            //        update_dirty();
            //        update();
            //    });

            //    return sizer;
            //};
            ////BBS
            //Line line = optgroup->create_single_option_line("extruder_colour", "", extruder_idx);
            //line.append_widget(reset_to_filament_color);
            //optgroup->append_line(line);
#endif
    }

    // The page holds only the "#0" controls, so register every extruder's options with the search
    // index under "Extruder N"; a search hit selects that extruder (TabPrinter::activate_option()).
    // A publish tab has no sidebar of its own and must leave the app's search index untouched.
    // The extruders a printer selected earlier had beyond this one's are dropped, so that the search
    // and the Speed Dial offer none of their pages.
    if (!m_publish_host)
        if (Page *page = extruder_page()) {
            auto &index = wxGetApp().sidebar().settings_index();
            for (auto &group : page->m_optgroups) {
                group->set_config_category_and_type(page->title(), m_type);
                for (auto &opt : group->opt_map()) {
                    if (opt.second.second < 0)
                        continue;
                    for (size_t i = 0; i < m_extruders_count; ++i) {
                        const wxString category = m_extruders_count > 1 ? wxString::Format("Extruder %d", int(i + 1)) : wxString("Extruder");
                        index.add_key(opt.second.first + "#" + std::to_string(i), m_type, group->title, category, group->icon);
                    }
                    index.remove_indexed_keys(opt.second.first, m_type, m_extruders_count);
                }
            }
        }

    Thaw();

    m_extruders_count_old = m_extruders_count;

    if (from_initial_build && m_printer_technology == ptSLA)
        return; // next part of code is no needed to execute at this moment

    rebuild_page_tree();

    // Reload preset pages with current configuration values
    reload_config();

    // apply searcher with current configuration
    if (!m_publish_host)
        apply_searcher();
}

// this gets executed after preset is loaded and before GUI fields are updated
void TabPrinter::on_preset_loaded()
{
    // R8: reset the belt-tilt transition tracking to reflect the freshly loaded preset WITHOUT
    // running update_fff()'s reset logic. on_preset_loaded() is called from Tab::load_current_preset()
    // on every printer preset load, right before update()->update_fff(). Seeding m_was_belt_printer
    // from the loaded preset's belt_printer flag means a preset switch (belt preset -> non-belt preset)
    // enters update_fff() with m_was_belt_printer==false, so the belt->off clear branch is skipped and
    // the newly loaded preset's manual tilt is preserved. An in-place belt toggle does NOT go through
    // here (only through on_value_change->update), so m_was_belt_printer stays true there and the clear
    // still fires. Seed m_belt_synced_tilt from the loaded tilt as a safeguard.
    m_was_belt_printer   = m_config->opt_bool("belt_printer");
    m_belt_synced_tilt_x = m_config->opt_float("build_plate_tilt_x");
    m_belt_synced_tilt_y = m_config->opt_float("build_plate_tilt_y");

    // Orca
    //update nozzle_volume_type
    const Preset& current_printer = m_preset_bundle->printers.get_selected_preset();
    const Preset* base_printer = m_preset_bundle->printers.get_preset_base(current_printer);
    if (!base_printer)
        base_printer = &current_printer;
    std::string base_name = base_printer->name;
    // update the extruders count field
    auto   *nozzle_diameter = dynamic_cast<const ConfigOptionFloats*>(m_config->option("nozzle_diameter"));
    size_t extruders_count = nozzle_diameter->values.size();
    // update the GUI field according to the number of nozzle diameters supplied
    if (m_extruders_count != extruders_count)
        extruders_count_changed(extruders_count);

    m_extruder_variant_list = m_config->option<ConfigOptionStrings>("printer_extruder_variant")->values;

    if (base_name != m_base_preset_name) {
        bool use_default_nozzle_volume_type = true;
        m_base_preset_name = base_name;
        std::string prev_nozzle_volume_type = wxGetApp().app_config->get_nozzle_volume_types_from_config(base_name);
        if (!prev_nozzle_volume_type.empty()) {
            ConfigOptionEnumsGeneric* nozzle_volume_type_option = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
            if (nozzle_volume_type_option->deserialize(prev_nozzle_volume_type)) {
                use_default_nozzle_volume_type = false;
            }
        }
        if (use_default_nozzle_volume_type) {
            m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = current_printer.config.option<ConfigOptionEnumsGeneric>("default_nozzle_volume_type")->values;
        }

        // Changing printer model drops any Filament Track Switch context from the previous
        // printer; clear both device-derived flags so a switch-less printer never inherits a
        // stale installed/active state (re-derived by device sync when a printer is connected).
        if (auto* has_switcher = m_preset_bundle->project_config.opt<ConfigOptionBool>("has_filament_switcher"))
            has_switcher->value = false;
        if (auto* dynamic_map = m_preset_bundle->project_config.opt<ConfigOptionBool>("enable_filament_dynamic_map"))
            dynamic_map->value = false;
        // Orca: also clear the sidebar switcher status icon on printer-model change (mirrors BBS's
        // reset_fila_switch on machine change); it re-derives from device sync once a printer connects.
        if (wxGetApp().plater())
            wxGetApp().plater()->sidebar().reset_fila_switch();
    }

    // Purge mode selection is only meaningful for printers with multiple sub-nozzles per
    // extruder (prime saving) or fast-purge support; reset stale project values that the
    // current printer cannot honor and toggle the sidebar button accordingly.
    auto extruder_max_nozzle_count = current_printer.config.option<ConfigOptionIntsNullable>("extruder_max_nozzle_count");
    bool has_multiple_nozzle = extruder_max_nozzle_count &&
        std::any_of(extruder_max_nozzle_count->values.begin(), extruder_max_nozzle_count->values.end(),
                    [](int v) { return v > 1 && v != ConfigOptionIntsNullable::nil_value(); });
    auto support_fast_purge_opt = current_printer.config.option<ConfigOptionBool>("support_fast_purge_mode");
    bool support_fast_purge     = support_fast_purge_opt ? support_fast_purge_opt->value : false;
    bool show_purge_mode        = has_multiple_nozzle || support_fast_purge;
    if (auto *prime_volume_mode = m_preset_bundle->project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")) {
        if (!show_purge_mode)
            prime_volume_mode->value = PrimeVolumeMode::pvmDefault;
        else if (!has_multiple_nozzle && prime_volume_mode->value == PrimeVolumeMode::pvmSaving)
            prime_volume_mode->value = PrimeVolumeMode::pvmDefault;
        else if (!support_fast_purge && prime_volume_mode->value == PrimeVolumeMode::pvmFast)
            prime_volume_mode->value = PrimeVolumeMode::pvmDefault;
    }
    if (wxGetApp().plater())
        wxGetApp().plater()->sidebar().enable_purge_mode_btn(show_purge_mode);

    // Sidebar nozzle-count badge on the extruder cards. The `extruder_nozzle_stats` key is session-only —
    // saved presets never carry it, so any preset switch rebuilds the edited config without it — so
    // re-baseline it whenever it is missing (each extruder gets extruder_max_nozzle_count nozzles of its
    // selected volume type), then refresh the badges. Idempotent, so run on every preset load.
    if (wxGetApp().plater())
        wxGetApp().plater()->sidebar().enable_nozzle_count_edit(has_multiple_nozzle);
    const auto *nozzle_stats = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionStrings>("extruder_nozzle_stats");
    if (nozzle_stats == nullptr || nozzle_stats->values.empty())
        seedExtruderNozzleStats(m_preset_bundle);
    if (auto *nozzle_volume_type = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type"))
        for (size_t idx = 0; idx < nozzle_volume_type->values.size(); ++idx)
            updateNozzleCountDisplay(m_preset_bundle, idx, NozzleVolumeType(nozzle_volume_type->values[idx]));
}

void TabPrinter::update_pages()
{
    // update m_pages ONLY if printer technology is changed
    const PrinterTechnology new_printer_technology = m_presets->get_edited_preset().printer_technology();
    if (new_printer_technology == m_printer_technology)
        return;

    //clear all active pages before switching
    clear_pages();

    // set m_pages to m_pages_(technology before changing)
    m_printer_technology == ptFFF ? m_pages.swap(m_pages_fff) : m_pages.swap(m_pages_sla);

    // build Tab according to the technology, if it's not exist jet OR
    // set m_pages_(technology after changing) to m_pages
    // m_printer_technology will be set by Tab::load_current_preset()
    if (new_printer_technology == ptFFF)
    {
        if (m_pages_fff.empty())
        {
            build_fff();
            if (m_extruders_count > 1)
            {
                m_preset_bundle->update_multi_material_filament_presets();
                on_value_change("extruders_count", m_extruders_count);
            }
        }
        else
            m_pages.swap(m_pages_fff);

         wxGetApp().obj_list()->update_objects_list_filament_column(m_extruders_count);
    }
    else
        m_pages_sla.empty() ? build_sla() : m_pages.swap(m_pages_sla);

    rebuild_page_tree();
}

void TabPrinter::reload_config()
{
    Tab::reload_config();

    // "extruders_count" doesn't update from the update_config(),
    // so update it implicitly
    if (m_active_page && m_active_page->title() == "Multimaterial")
        m_active_page->set_value("extruders_count", int(m_extruders_count));

    if (m_config) {
        // imex_tool_layout / imex_viz_theme are now real enum options handled by
        // standard Choice fields; only the modes grid still needs explicit re-sync
        // because it spans three options at once and isn't a Field.
        if (m_imex_modes_ctrl) {
            int n_cols = 0, n_rows = 0, layout = 0;
            imex_grid_shape(m_config, n_cols, n_rows, layout);
            m_imex_modes_ctrl->set_grid_size(n_cols, n_rows, layout);
            m_imex_modes_ctrl->load_from_config(*m_config);
        }
    }
}

void TabPrinter::activate_selected_page(std::function<void()> throw_if_canceled)
{
    Tab::activate_selected_page(throw_if_canceled);

    // "extruders_count" doesn't update from the update_config(),
    // so update it implicitly
    if (m_active_page && m_active_page->title() == "Multimaterial")
        m_active_page->set_value("extruders_count", int(m_extruders_count));

}

void TabPrinter::clear_pages()
{
    Tab::clear_pages();
    m_reset_to_filament_color = nullptr;
    m_imex_modes_ctrl   = nullptr;
}

std::vector<InputShaperType> input_shaper_types_for_flavor(GCodeFlavor flavor)
{
    switch (flavor) {
    case GCodeFlavor::gcfKlipper:
        return {
            InputShaperType::Default,
            InputShaperType::ZV,
            InputShaperType::MZV,
            InputShaperType::ZVD,
            InputShaperType::EI,
            InputShaperType::TwoHumpEI,
            InputShaperType::ThreeHumpEI,
            InputShaperType::Disable
        };
    case GCodeFlavor::gcfRepRapFirmware:
        return {
            InputShaperType::Default,
            InputShaperType::MZV,
            InputShaperType::ZVD,
            InputShaperType::ZVDD,
            InputShaperType::ZVDDD,
            InputShaperType::EI2,
            InputShaperType::EI3,
            InputShaperType::DAA,
            InputShaperType::Disable
        };
    case GCodeFlavor::gcfMarlinFirmware:
        return {
            InputShaperType::ZV,
            InputShaperType::Disable
        };
    default:
        return {
            InputShaperType::Default,
            InputShaperType::Disable
        };
    }
}

void TabPrinter::update_input_shaper_menu(GCodeFlavor flavor)
{
    if (m_presets->get_edited_preset().printer_technology() != ptFFF)
        return;

    const std::vector<InputShaperType> allowed = input_shaper_types_for_flavor(flavor);
    if (allowed.empty())
        return;

    const InputShaperType current = m_config->opt_enum<InputShaperType>("input_shaping_type");
    const bool needs_reset = std::find(allowed.begin(), allowed.end(), current) == allowed.end();
    const InputShaperType desired = needs_reset ? allowed.front() : current;

    if (needs_reset && current != desired) {
        DynamicPrintConfig new_conf = *m_config;
        new_conf.set_key_value("input_shaping_type", new ConfigOptionEnum<InputShaperType>(desired));
        m_config_manipulation.apply(m_config, &new_conf);
    }

    Page* owning_page = nullptr;
    Field* field = get_field("input_shaping_type", &owning_page);
    if (field == nullptr)
        return;

    auto choice_field = dynamic_cast<Choice*>(field);
    if (choice_field == nullptr)
        return;

    auto combo = dynamic_cast<ComboBox*>(choice_field->getWindow());
    if (combo == nullptr)
        return;

    const ConfigOptionDef* def = m_config->def()->get("input_shaping_type");
    if (def == nullptr)
        return;

    const auto& labels = def->enum_labels;
    const auto& values = def->enum_values;

    wxWindowUpdateLocker locker(combo);
    combo->Clear();

    for (InputShaperType type : allowed) {
        const size_t idx = static_cast<size_t>(type);
        wxString label;
        if (idx < labels.size() && !labels[idx].empty())
            label = _(labels[idx]);
        else if (idx < values.size())
            label = wxString::FromUTF8(values[idx].c_str());
        else
            label = wxString::Format("%d", static_cast<int>(type));

        combo->Append(label, wxNullBitmap,
            reinterpret_cast<void*>(static_cast<uintptr_t>(static_cast<int>(type))));
    }

    if (combo->GetCount() == 0)
        return;

    choice_field->set_value(static_cast<int>(desired), false);
}

void TabPrinter::on_gcode_flavor_changed()
{
    auto* flavor_option = m_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    if (!flavor_option)
        return;
    update_input_shaper_menu(flavor_option->value);
}

void TabPrinter::toggle_options()
{
    if (!m_active_page || m_presets->get_edited_preset().printer_technology() == ptSLA)
        return;

    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");

    //BBS: whether the preset is Bambu Lab printer
    bool is_BBL_printer = false;
    if (m_preset_bundle) {
       is_BBL_printer = wxGetApp().preset_bundle->is_bbl_vendor();
    }

    bool have_multiple_extruders = true;
    //m_extruders_count > 1;
    //if (m_active_page->title() == "Custom G-code") {
    //    toggle_option("change_filament_gcode", have_multiple_extruders);
    //}
    if (m_active_page->title() == L("Basic information")) {
        const auto &printer_cfg = m_preset_bundle->printers.get_edited_preset().config;

        // SoftFever: hide BBL specific settings
        for (auto el : {"scan_first_layer", "bbl_calib_mark_logo", "bbl_use_printhost"})
            toggle_line(el, is_BBL_printer, -1, _L("This setting requires a Bambu Lab printer."));

        // SoftFever: hide non-BBL settings
        for (auto el : {"use_firmware_retraction", "use_relative_e_distances", "support_multi_bed_types", "pellet_modded_printer", "bed_mesh_max", "bed_mesh_min", "bed_mesh_probe_distance", "adaptive_bed_mesh_margin", "thumbnails"})
          toggle_line(el, !is_BBL_printer, -1, _L("This setting is unavailable for Bambu Lab printers."));

        bool gcf_is_marlin_firmware = m_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor")->value == GCodeFlavor::gcfMarlinFirmware;
        toggle_line("enable_power_loss_recovery", is_BBL_printer || gcf_is_marlin_firmware, -1,
            _L("Power loss recovery requires a Bambu Lab printer or the Marlin firmware G-code flavor."));

        // Belt printer: show belt-specific settings only when belt_printer is enabled.
        bool is_belt = m_config->opt_bool("belt_printer");
        const wxString belt_plate_tilt_reason = _L("Build plate tilt is derived from the belt tilt on belt printers.");
        // update_fff() derives build_plate_tilt_{x,y} from the belt tilt on a belt
        // printer, so an edit here would be overwritten; keep them read-only there.
        toggle_option("build_plate_tilt_x", !is_belt, -1, belt_plate_tilt_reason);
        toggle_option("build_plate_tilt_y", !is_belt, -1, belt_plate_tilt_reason);
        bool expert_or_above = (m_mode >= comExpert);
        const wxString belt_printer_reason = _L("Enable belt printer mode to use this setting.");
        toggle_line("belt_printer_infinite_y", is_belt, -1, belt_printer_reason);
        // Belt tilt: the sole mesh-side belt transform (visible by default in belt mode).
        toggle_line("belt_slice_rotation_angle", is_belt, -1, belt_printer_reason);
        toggle_line("belt_slice_rotation", is_belt, -1, belt_printer_reason);

        // Remap, back-transform, and global mesh-transforms toggles are gated by belt
        // mode here; finer mode-based visibility is handled by each option's
        // ConfigOptionMode in PrintConfig.cpp. The axis remap is Develop-only: a
        // printer profile sets it once for its kinematics, and a wrong value sends
        // the gantry outside the machine.
        for (auto el : {"gcode_remap_x", "gcode_remap_y", "gcode_remap_z"})
            toggle_line(el, is_belt, -1, belt_printer_reason);

        // Rotation is the only mesh-side belt transform.  Gray out its angle when no
        // rotation axis is selected.
        auto rot_axis = m_config->option<ConfigOptionEnum<BeltRotationAxis>>("belt_slice_rotation")->value;
        toggle_option("belt_slice_rotation_angle",  is_belt && rot_axis != BeltRotationAxis::None, -1,
            _L("Enable belt printer mode and select a belt rotation axis to edit its angle."));

        // Machine-frame transform: derived from the belt tilt.  Only the expert
        // decouple override is exposed; its angle is shown only when decoupled.
        toggle_line("belt_frame_tilt_decouple", is_belt && expert_or_above, -1,
            _L("Enable belt printer mode and select Expert or Developer settings visibility to use this setting."));
        toggle_line("belt_frame_tilt_angle",
                    is_belt && expert_or_above && m_config->opt_bool("belt_frame_tilt_decouple"), -1,
            _L("Enable belt printer mode, select Expert or Developer settings visibility, and decouple the machine frame tilt to edit its angle."));


        toggle_line("belt_support_floor_offset", is_belt, -1, belt_printer_reason);
        const bool support_parallel_printheads = printer_cfg.opt_bool("support_parallel_printheads");
        toggle_line("parallel_printheads_count", support_parallel_printheads, -1, _L("Enable support for parallel printheads to edit their count."));

        const size_t exclusion_extruder_count = m_preset_bundle->get_printer_extruder_count();
        // UI visibility follows the selected mode even before any volumes are
        // entered. The runtime resolver still ignores empty configurations.
        const BedExcludeVolumeMode exclusion_mode = m_config->opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode");
        // Legacy areas and collision volumes are additive. Keep the established
        // material keep-out editable while the opt-in motion constraints exist.
        toggle_option("bed_exclude_area", true);
        toggle_line("bed_exclude_volume_mode", exclusion_extruder_count > 1, -1,
            _L("Collision volume mode selection requires multiple extruders."));
        toggle_line("bed_exclude_volumes", exclusion_extruder_count <= 1 || exclusion_mode != BedExcludeVolumeMode::PerExtruder, -1,
            _L("Select a shared collision volume mode or use a single-extruder printer to edit this setting."));

        toggle_line("fan_direction", m_config->opt_bool("auxiliary_fan"), -1, _L("Enable the auxiliary fan to edit its direction."));

        // The cooling filter and air filtration are alternative accessories: show only the one the printer supports.
        toggle_line("support_air_filtration", !m_config->opt_bool("support_cooling_filter"), -1,
            _L("Air filtration and the cooling filter are alternative accessories; disable cooling filter support to use air filtration."));
        toggle_line("cooling_filter_enabled", m_config->opt_bool("support_cooling_filter"), -1,
            _L("Enable cooling filter support in the printer profile to use this setting."));
    }


    if (m_active_page->title() == L("Machine G-code")) {
        PresetBundle *preset_bundle = wxGetApp().preset_bundle;
        std::string   printer_type  = preset_bundle->printers.get_edited_preset().get_printer_type(preset_bundle);
        toggle_line("wrapping_detection_gcode", DevPrinterConfigUtil::support_wrapping_detection(printer_type), -1,
            _L("The selected printer does not support wrapping detection."));
    }

    if (m_active_page->title() == L("Multimaterial")) {
        // Orca-Belt: belt printers use the belt purge tower instead of the classic
        // wipe tower — show its enable only on belt printers, and hide the classic
        // wipe-tower fields there (the classic tower's G-code bypasses the belt transform).
        const bool is_belt_printer = m_config->opt_bool("belt_printer");
        toggle_line("enable_belt_purge_tower", is_belt_printer, -1, _L("Enable belt printer mode to use the belt purge tower."));

        const bool supports_wipe_tower_2 = !is_BBL_printer && m_config->opt_enum<WipeTowerType>("wipe_tower_type") == WipeTowerType::Type2;
        toggle_line("wipe_tower_type", !is_BBL_printer && !is_belt_printer, -1,
            _L("Wipe tower type selection is unavailable for Bambu Lab printers and belt printers."));
        // SoftFever: hide specific settings for BBL printer
        for (auto el : {
                 "enable_filament_ramming",
                 "cooling_tube_retraction",
                 "cooling_tube_length",
                 "parking_pos_retraction",
                 "extra_loading_move",
                 "high_current_on_filament_swap",
             })
            toggle_option(el, supports_wipe_tower_2, -1, _L("Select wipe tower Type 2 on a non-Bambu printer to use this setting."));

        auto bSEMM = m_config->opt_bool("single_extruder_multi_material");
        if (!bSEMM && m_config->opt_bool("manual_filament_change")) {
            DynamicPrintConfig new_conf = *m_config;
            new_conf.set_key_value("manual_filament_change", new ConfigOptionBool(false));
            load_config(new_conf);
        }
        toggle_option("extruders_count", !bSEMM, -1, _L("Extruder count cannot be edited in single extruder multimaterial mode."));
        toggle_option("manual_filament_change", bSEMM, -1, _L("Enable single extruder multimaterial mode to use manual filament changes."));
        toggle_option("purge_in_prime_tower", bSEMM && supports_wipe_tower_2, -1,
            _L("Enable single extruder multimaterial mode with wipe tower Type 2 on a non-Bambu printer to use this setting."));

        // IDEX/IQEX: show carriage config options only when is_imex is enabled
        bool is_imex = m_config->opt_bool("is_imex");
        const wxString imex_reason = _L("Enable IDEX/IQEX printer mode to use this setting.");
        for (auto el : {"imex_gantry_count", "imex_tools_per_gantry",
                        "imex_nozzle_clearance_x", "imex_nozzle_clearance_y",
                        "imex_carriage_margin"})
            toggle_option(el, is_imex, -1, imex_reason);
        toggle_option("imex_tool_layout", is_imex, -1, imex_reason);
        toggle_option("imex_viz_theme",   is_imex, -1, imex_reason);
        toggle_option("imex_firmware_managed_zones", is_imex, -1, imex_reason);
        if (m_imex_modes_ctrl) m_imex_modes_ctrl->set_applicable(is_imex);

        // IDEX/IQEX: the tool_layout dropdown carries 4 corner values
        // (front-left / front-right / rear-left / rear-right) in storage, but front/rear
        // is meaningless on single-gantry setups. Collapse the dropdown to just two
        // items ("Left" / "Right") when imex_gantry_count == 1 — mapped to front-left
        // and front-right internally — and normalize any stored rear-* selection to its
        // front-* equivalent so the displayed selection always matches the stored value.
        if (is_imex) {
            if (Field* layout_field = get_field("imex_tool_layout"); layout_field) {
                if (auto* choice = dynamic_cast<Choice*>(layout_field); choice) {
                    const int gantry_count = std::max(1, imex_cfg_int(*m_config, "imex_gantry_count"));
                    // Not const: the rear-* -> front-* normalization below reassigns it.
                    int current_val =
                        static_cast<int>(imex_cfg_enum<ImexToolLayout>(*m_config, "imex_tool_layout"));

                    // Normalize rear-* → front-* when collapsing to 1 gantry.
                    if (gantry_count == 1 && (current_val == static_cast<int>(ImexToolLayout::RearLeft)
                                           || current_val == static_cast<int>(ImexToolLayout::RearRight))) {
                        ImexToolLayout normalized = (current_val == static_cast<int>(ImexToolLayout::RearLeft))
                                                  ? ImexToolLayout::FrontLeft
                                                  : ImexToolLayout::FrontRight;
                        DynamicPrintConfig new_conf = *m_config;
                        new_conf.set_key_value("imex_tool_layout",
                                               new ConfigOptionEnum<ImexToolLayout>(normalized));
                        load_config(new_conf);
                        current_val = static_cast<int>(normalized);
                    }

                    wxArrayString items;
                    if (gantry_count >= 2) {
                        items.Add(_L("Front-left"));
                        items.Add(_L("Front-right"));
                        items.Add(_L("Rear-left"));
                        items.Add(_L("Rear-right"));
                    } else {
                        items.Add(_L("Left"));
                        items.Add(_L("Right"));
                    }
                    choice->set_values(items);
                    choice->set_value(boost::any(current_val), false);
                }
            }
        }

        // Orca: "Tool change on wipe tower" only makes sense for multi-extruder (multi-toolhead) printers
        // using a Type 2 wipe tower. SEMM already always travels to the tower as part of the purge,
        // so the option is irrelevant there.
        const size_t extruders_count = m_config->option<ConfigOptionFloats>("nozzle_diameter")->size();
        const wxString tool_change_tower_reason = _L("Use multiple extruders with wipe tower Type 2 on a non-Bambu printer and disable single extruder multimaterial mode.");
        toggle_option("tool_change_on_wipe_tower", !bSEMM && supports_wipe_tower_2 && extruders_count > 1, -1, tool_change_tower_reason);
        toggle_option("wait_for_temp_on_wipe_tower", !bSEMM && supports_wipe_tower_2 && extruders_count > 1, -1, tool_change_tower_reason);
    }
    if (m_active_page->title() == L("Extruder") && m_extruders_count > 0)
    {
        // Orca: the single Extruder page edits the extruder selected on the variant switch; its
        // controls carry field index 0 (i), the values are read for `extruder`.
        const size_t i        = 0;
        const size_t extruder = std::min<size_t>(size_t(get_current_active_extruder()), m_extruders_count - 1);
        const int    variant_index = extruder_variant_index(int(extruder));
        bool have_retract_length = m_config->opt_float("retraction_length", variant_index) > 0;
        const wxString retraction_reason = _L("Set retraction length above zero or enable firmware retraction to use this setting.");

        const wxString extruder_geometry_reason = _L("The extruder printable area and height are fixed by the printer profile.");
        toggle_option("extruder_printable_area", false, i, extruder_geometry_reason);          // disable
        const wxString dual_extruder_reason = _L("This setting is shown for printers with exactly two extruders.");
        toggle_line("extruder_printable_area", m_preset_bundle->get_printer_extruder_count() == 2, i,
            dual_extruder_reason);  //hide
        const bool per_extruder_exclusions =
            m_config->opt_enum<BedExcludeVolumeMode>("bed_exclude_volume_mode") == BedExcludeVolumeMode::PerExtruder;
        toggle_line("extruder_bed_exclude_volumes", m_preset_bundle->get_printer_extruder_count() > 1 && per_extruder_exclusions, i,
            _L("Select per-extruder collision volumes on a printer with multiple extruders to edit this setting."));
        toggle_option("extruder_printable_height", false, i, extruder_geometry_reason);
        toggle_line("extruder_printable_height", m_preset_bundle->get_printer_extruder_count() == 2, i, dual_extruder_reason);

        // when using firmware retraction, firmware decides retraction length
        bool use_firmware_retraction = m_config->opt_bool("use_firmware_retraction");
        toggle_option("retract_length", !use_firmware_retraction, i, _L("Retraction length is controlled by the firmware while firmware retraction is enabled."));

        // user can customize travel length if we have retraction length or we"re using
        // firmware retraction
        toggle_option("retraction_minimum_travel", have_retract_length || use_firmware_retraction, i, retraction_reason);

        // user can customize other retraction options if retraction is enabled
        //BBS
        bool retraction = have_retract_length || use_firmware_retraction;
        std::vector<std::string> vec = {"z_hop", "retract_when_changing_layer"};
        for (auto el : vec)
            toggle_option(el, retraction, i, retraction_reason);

        // retract lift above / below + enforce only applies if using retract lift
        vec.resize(0);
        vec = {"retract_lift_above", "retract_lift_below", "retract_lift_enforce"};
        for (auto el : vec)
          toggle_option(el, retraction && (m_config->opt_float("z_hop", variant_index) > 0), i,
              _L("Enable retraction and set Z hop above zero to use this setting."));

        // some options only apply when not using firmware retraction
        vec.resize(0);
        vec = {"retraction_speed", "deretraction_speed", "retract_before_wipe", "retract_after_wipe",
               "retract_length", "retract_restart_extra", "wipe_distance"};
        for (auto el : vec)
            //BBS
            toggle_option(el, retraction && !use_firmware_retraction, i,
                _L("Set retraction length above zero and disable firmware retraction to edit this setting."));

        bool wipe = retraction && m_config->opt_bool("wipe", variant_index);

        // Orca:
        double retract_before_wipe = m_config->option<ConfigOptionPercents>("retract_before_wipe")->get_at(variant_index);
        double retract_after_wipe  = m_config->option<ConfigOptionPercents>("retract_after_wipe")->get_at(variant_index);

        toggle_option("retract_before_wipe", wipe && !is_approx(retract_after_wipe, 100.), i,
            // xgettext:no-c-format, no-boost-format
            _L("Enable retraction and wiping, and set retract after wipe below 100% to edit retract before wipe."));
        toggle_option("retract_after_wipe", wipe && !is_approx(retract_before_wipe, 100.), i,
            // xgettext:no-c-format, no-boost-format
            _L("Enable retraction and wiping, and set retract before wipe below 100% to edit retract after wipe."));

        if (use_firmware_retraction && wipe && retract_before_wipe < 100.0) {
            //wxMessageDialog dialog(parent(),
            MessageDialog dialog(parent(),
                _(L("The Retract before wipe option could be only 100% when using the Firmware Retraction mode.\n"
                    "\nShall I set it to 100% in order to enable Firmware Retraction?")),
                _(L("Firmware Retraction")), wxICON_WARNING | wxYES | wxNO);

            DynamicPrintConfig new_conf = *m_config;
            if (dialog.ShowModal() == wxID_YES) {
                auto wipe = static_cast<ConfigOptionBools*>(m_config->option("wipe")->clone());
                auto retract_before_wipe = static_cast<ConfigOptionPercents*>(m_config->option("retract_before_wipe")->clone());
                for (size_t w = 0; w < wipe->values.size(); w++) {
                    wipe->values[w] = false;
                    retract_before_wipe->values[w] = 100.0;
                }
                new_conf.set_key_value("wipe", wipe);
                new_conf.set_key_value("retract_before_wipe", retract_before_wipe);
            }
            else {
                new_conf.set_key_value("use_firmware_retraction", new ConfigOptionBool(false));
            }
            load_config(new_conf);
        }
        // BBS
        toggle_option("wipe_distance", wipe, i, _L("Enable retraction and wiping to edit wipe distance."));

        toggle_option("retract_length_toolchange", have_multiple_extruders, i, _L("This setting requires multiple extruders."));

        bool toolchange_retraction = m_config->opt_float("retract_length_toolchange", variant_index) > 0;
        toggle_option("retract_restart_extra_toolchange", have_multiple_extruders && toolchange_retraction, i,
            _L("Use multiple extruders and set tool change retraction length above zero to edit this setting."));

        toggle_option("long_retractions_when_cut", !use_firmware_retraction && m_config->opt_int("enable_long_retraction_when_cut"), i,
            _L("Disable firmware retraction and allow long retraction when cutting to use this setting."));
        toggle_line("retraction_distances_when_cut", m_config->opt_bool("long_retractions_when_cut", variant_index), i,
            _L("Enable long retraction when cutting to edit the retraction distance."));

        toggle_option("travel_slope", m_config->opt_enum("z_hop_types", variant_index) != ZHopType::zhtNormal, i,
            _L("Select a Z hop type other than Normal to edit travel slope."));
    }

    if (m_active_page->title() == L("Motion ability")) {
        auto gcf = m_config->option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor")->value;
        update_input_shaper_menu(gcf);

        // Orca: use booleans to avoid repeated comparisons with enum values
        const bool gcf_is_marlin_legacy = gcf == GCodeFlavor::gcfMarlinLegacy;
        const bool gcf_is_marlin_firmware = gcf == GCodeFlavor::gcfMarlinFirmware;
        const wxString marlin_firmware_reason = _L("This setting requires the Marlin firmware G-code flavor.");
        const bool gcf_is_klipper = gcf == GCodeFlavor::gcfKlipper;
        const bool gcf_is_reprap_firmware = gcf == GCodeFlavor::gcfRepRapFirmware;

        const wxString travel_acceleration_reason = _L("Travel acceleration limits are unavailable for the Marlin legacy and Klipper G-code flavors.");
        // Keep unsupported motion limits visible so their disabled tooltips explain the firmware requirement.
        toggle_option("machine_max_acceleration_travel", !gcf_is_marlin_legacy && !gcf_is_klipper, 0, travel_acceleration_reason);
        toggle_option("machine_max_junction_deviation", gcf_is_marlin_firmware, 0, marlin_firmware_reason);

        // Check if junction deviation value is non-zero and firmware is Marlin
        bool enable_jerk = !gcf_is_marlin_firmware;
        const wxString junction_deviation_jerk_reason = _L("Jerk limits are unavailable while Marlin uses nonzero junction deviation.");
        if (gcf_is_marlin_firmware) {
            const auto *junction_deviation = m_config->option<ConfigOptionFloats>("machine_max_junction_deviation");
            if (junction_deviation != nullptr) {
                const auto &values = junction_deviation->values;
                enable_jerk = std::all_of(values.begin(), values.end(), [](double val) { return val == 0.0; });
            } else {
                enable_jerk = true;
            }
        }
        toggle_option("machine_max_jerk_x", enable_jerk, 0, junction_deviation_jerk_reason);
        toggle_option("machine_max_jerk_y", enable_jerk, 0, junction_deviation_jerk_reason);
        toggle_option("machine_max_jerk_z", enable_jerk, 0, junction_deviation_jerk_reason);
        toggle_option("machine_max_jerk_e", enable_jerk, 0, junction_deviation_jerk_reason);

        bool emittable_limits = gcf_is_marlin_legacy || gcf_is_marlin_firmware || gcf_is_reprap_firmware;
        toggle_option("emit_machine_limits_to_gcode", emittable_limits, -1,
            _L("Emitting machine limits requires the Marlin legacy, Marlin or RepRapFirmware G-code flavor."));

        bool resonance_avoidance = m_config->opt_bool("resonance_avoidance");
        const wxString resonance_avoidance_reason = _L("Enable resonance avoidance to edit its speed range.");
        toggle_option("min_resonance_avoidance_speed", resonance_avoidance, -1, resonance_avoidance_reason);
        toggle_option("max_resonance_avoidance_speed", resonance_avoidance, -1, resonance_avoidance_reason);

        bool input_shaping_compatible = gcf_is_marlin_firmware || gcf_is_reprap_firmware;

        for (auto is : {"input_shaping_emit", "input_shaping_type", "input_shaping_freq_x", "input_shaping_freq_y",
                            "input_shaping_damp_x", "input_shaping_damp_y"})
                toggle_line(is, input_shaping_compatible, -1, _L("This input shaping setting requires the Marlin or RepRapFirmware G-code flavor."));

        if (input_shaping_compatible) {
            bool emit_machine_limits_to_gcode = m_config->opt_bool("emit_machine_limits_to_gcode");
            toggle_option("input_shaping_emit", emit_machine_limits_to_gcode, -1, _L("Enable emitting machine limits to G-code to emit input shaping settings."));
            bool input_shaping_emit = emit_machine_limits_to_gcode && m_config->opt_bool("input_shaping_emit");
            const wxString input_shaping_reason = _L("Enable emitting machine limits and input shaping to G-code to edit this setting.");
            toggle_option("input_shaping_type", input_shaping_emit, -1, input_shaping_reason);
            toggle_option("input_shaping_freq_x", input_shaping_emit, -1, input_shaping_reason);
            const wxString input_shaping_y_reason = _L("Enable emitting machine limits and input shaping to G-code with the Marlin firmware G-code flavor to edit separate Y-axis values.");
            toggle_option("input_shaping_freq_y", input_shaping_emit && !gcf_is_reprap_firmware, -1, input_shaping_y_reason);
            toggle_option("input_shaping_damp_x", input_shaping_emit, -1, input_shaping_reason);
            toggle_option("input_shaping_damp_y", input_shaping_emit && !gcf_is_reprap_firmware, -1, input_shaping_y_reason);
        }

    }
}

// Orca:
void TabPrinter::on_value_change(const std::string& opt_key, const boost::any& value)
{
    if (m_preset_bundle != wxGetApp().preset_bundle) return;
    // This override clamps wipe options before calling the base, so the snapshot of the config
    // before the Tab's own handling has to be taken here or those writes would never reach the
    // host's preset.
    PublishHandlingSnapshot snapshot(*this);
    if (wxGetApp().plater() == nullptr || m_config_manipulation.is_applying())
        return;

    const int pos = opt_key.find("#");
    // Orca: fields of the single Extruder page keep index 0 but edit the selected extruder.
    const int data_idx = pos > 0 ? extruder_page_data_index(opt_key) : -1;

    if (pos > 0) {
        std::string temp_str = opt_key;
        boost::erase_head(temp_str, pos + 1);
        int orig_opt_idx = static_cast<size_t>(atoi(temp_str.c_str()));
        int opt_idx = orig_opt_idx >= 0 ? orig_opt_idx : 0;
        if (data_idx >= 0)
            opt_idx = data_idx;

        std::string opt_key_pure = opt_key;
        boost::erase_tail(opt_key_pure, opt_key_pure.size() - pos);

        if (opt_key_pure == "retract_after_wipe" || opt_key_pure == "retract_before_wipe") {
            auto percent_value_clamp = [](double percent_value) { return std::clamp(percent_value, 0., 100.); };
            double dvalue = boost::any_cast<double>(value);

            double retract_before_wipe = percent_value_clamp(opt_key_pure == "retract_before_wipe"
                ? dvalue : m_config->option<ConfigOptionPercents>("retract_before_wipe")->get_at(opt_idx));

            double retract_after_wipe = percent_value_clamp(opt_key_pure == "retract_after_wipe"
                ? dvalue : m_config->option<ConfigOptionPercents>("retract_after_wipe")->get_at(opt_idx));

            bool need_to_reload_config = false;

            if (percent_value_clamp(dvalue) != dvalue) {
                change_opt_value(*m_config, opt_key_pure, percent_value_clamp(dvalue), opt_idx);
                need_to_reload_config = true;
            }

            if (retract_after_wipe > 100. - retract_before_wipe) {
                change_opt_value(*m_config, "retract_after_wipe", 100. - retract_before_wipe, opt_idx);
                need_to_reload_config = true;
            }

            if (need_to_reload_config && !m_postpone_update_ui) {
                update_dirty();
                reload_config();
                update_tab_ui();
            }
        }
    }

    // Orca: report Extruder page changes as "key#<column>", as the former "Extruder N" pages did, so
    // per-extruder handling in Tab::on_value_change() sees the column that was edited. The sidebar's
    // shared Extruder page is one field set the switch re-targets, so it reports the extruder the
    // switch shows. A publish row draws the column its group resolved: for a variant-bearing option
    // that is a column, not an extruder, and the switch must not replace it. A field off this page
    // keeps the index its own id carries.
    if (data_idx >= 0)
        Tab::on_value_change(opt_key.substr(0, pos) + "#" +
                                 std::to_string(m_publish_host ? data_idx : get_current_active_extruder()),
                             value);
    else
        Tab::on_value_change(opt_key, value);
}

void TabPrinter::update()
{
    m_update_cnt++;
    m_presets->get_edited_preset().printer_technology() == ptFFF ? update_fff() : update_sla();
    m_update_cnt--;

    update_description_lines();
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();

    if (m_update_cnt == 0 && !m_publish_host)
        wxGetApp().mainframe->on_config_changed(m_config);
}

void TabPrinter::update_fff()
{
    // Sync IDEX/IQEX tool grid whenever carriage configuration changes.
    // set_grid_size() is a no-op when dimensions and layout are unchanged.
    // load_from_config() is gated on matches_config() — without that guard,
    // every keystroke in a row's textbox would destroy and rebuild the widget
    // (because notify() writes config → update_fff() runs → load_from_config()
    // detaches the textbox the user is typing in). The page-level reset still
    // refreshes the rows because that path actually changes the config, which
    // matches_config() then detects.
    if (m_imex_modes_ctrl) {
        int n_cols = 0, n_rows = 0, layout = 0;
        imex_grid_shape(m_config, n_cols, n_rows, layout);
        m_imex_modes_ctrl->set_grid_size(n_cols, n_rows, layout);
        if (!m_imex_modes_ctrl->matches_config(*m_config))
            m_imex_modes_ctrl->load_from_config(*m_config);
    }

    // Belt printer: auto-sync build_plate_tilt_{x,y} (which drives support gravity tilt)
    // from the belt slicing rotation, the single source of truth for the physical tilt.
    // Tilt about X drives tilt_x, tilt about Y drives tilt_y.
    //
    // R8: value-guessing (zeroing any tilt matching the dormant belt-derived tilt) wiped a
    // legitimate manual build_plate_tilt on a non-belt tilted-bed printer, because the belt
    // defaults (rotation=X, angle=45) make a manual tilt of 45 look belt-derived. Instead we
    // track the belt->non-belt transition and the exact values belt-sync wrote, and clear the
    // tilt only on a genuine in-place belt-off toggle, and only if the value is still what
    // belt-sync last wrote. Preset switches reset the tracking in on_preset_loaded(), so they
    // never trip the reset.
    if (m_config->opt_bool("belt_printer")) {
        auto rot_axis = m_config->option<ConfigOptionEnum<BeltRotationAxis>>("belt_slice_rotation")->value;
        const auto tilt = BeltTransformPipeline::physical_tilt(
            rot_axis, m_config->opt_float("belt_slice_rotation_angle"));
        if (m_config->opt_float("build_plate_tilt_x") != tilt.tilt_x_deg)
            m_config->set_key_value("build_plate_tilt_x", new ConfigOptionFloat(tilt.tilt_x_deg));
        if (m_config->opt_float("build_plate_tilt_y") != tilt.tilt_y_deg)
            m_config->set_key_value("build_plate_tilt_y", new ConfigOptionFloat(tilt.tilt_y_deg));
        // Remember exactly what belt-sync wrote, so an in-place belt-off toggle can distinguish
        // a still-belt-derived tilt (safe to clear) from a since-edited manual one (keep).
        m_belt_synced_tilt_x = tilt.tilt_x_deg;
        m_belt_synced_tilt_y = tilt.tilt_y_deg;
    } else if (m_was_belt_printer) {
        // Genuine in-place belt->off toggle on the same preset (on_preset_loaded() was not called
        // since the last update, so m_was_belt_printer still reflects belt mode). Clear each axis
        // only if it still holds the value belt-sync last wrote; a manual override is preserved.
        if (m_config->opt_float("build_plate_tilt_x") == m_belt_synced_tilt_x)
            m_config->set_key_value("build_plate_tilt_x", new ConfigOptionFloat(0.));
        if (m_config->opt_float("build_plate_tilt_y") == m_belt_synced_tilt_y)
            m_config->set_key_value("build_plate_tilt_y", new ConfigOptionFloat(0.));
    }
    m_was_belt_printer = m_config->opt_bool("belt_printer");

    toggle_options();
}

void TabPrinter::update_sla()
{ ; }

void Tab::update_ui_items_related_on_parent_preset(const Preset* selected_preset_parent)
{
    m_is_default_preset = selected_preset_parent != nullptr && selected_preset_parent->is_default;

    m_bmp_non_system = selected_preset_parent ? &m_bmp_value_unlock : &m_bmp_white_bullet;
    m_ttg_non_system = selected_preset_parent ? &m_ttg_value_unlock : &m_ttg_white_bullet_ns;
    m_tt_non_system  = selected_preset_parent ? &m_tt_value_unlock  : &m_ttg_white_bullet_ns;
}

//BBS: reactive the preset combo box
void Tab::reactive_preset_combo_box()
{
    if (!m_presets_choice) return;
    //BBS: add workaround to fix the issue caused by wxwidget 3.15 upgrading
    m_presets_choice->Enable(false);
    m_presets_choice->Enable(true);
}

// Initialize the UI from the current preset
void Tab::load_current_preset()
{
    m_option_state_registry.clear();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": enter, m_type %1%")%Preset::get_type_string(m_type);
    const Preset& preset = m_presets->get_edited_preset();
    std::vector<std::string> prev_variant_list;
    int prev_extruder_count = 0;

    update_btns_enabling();

    if (m_type == Slic3r::Preset::TYPE_PRINTER) {
        // For the printer profile, generate the extruder pages.
        if (preset.printer_technology() == ptFFF) {
            prev_variant_list = static_cast<TabPrinter*>(this)->m_extruder_variant_list;
            prev_extruder_count = static_cast<TabPrinter*>(this)->m_extruders_count;
            on_preset_loaded();
        }
        else
            wxGetApp().obj_list()->update_objects_list_filament_column(1);
    }
    if (m_type == Preset::TYPE_PRINT) {
        add_selected_process_columns_for_new_tools(*m_preset_bundle);
        if (auto tab = wxGetApp().plate_tab) {
            tab->m_config->apply(*m_config);
            tab->update_extruder_variants();
        }
        for (auto tab : wxGetApp().model_tabs_list) {
            tab->m_config->apply(*m_config);
            tab->update_extruder_variants();
        }
    }
    update();

    // Reload preset pages with the new configuration values.
    update_extruder_variants(-1, false);
    reload_config();

    update_ui_items_related_on_parent_preset(m_presets->get_selected_preset_parent());

//	m_undo_to_sys_btn->Enable(!preset.is_default);

#if 0
    // use CallAfter because some field triggers schedule on_change calls using CallAfter,
    // and we don't want them to be called after this update_dirty() as they would mark the
    // preset dirty again
    // (not sure this is true anymore now that update_dirty is idempotent)
    wxTheApp->CallAfter([this]
#endif
    {
        // checking out if this Tab exists till this moment
        if (!wxGetApp().checked_tab(this))
            return;
        update_tab_ui();

        // update show/hide tabs
        if (m_type == Slic3r::Preset::TYPE_PRINTER) {
            const PrinterTechnology printer_technology = m_presets->get_edited_preset().printer_technology();
            if (printer_technology != static_cast<TabPrinter*>(this)->m_printer_technology)
            {
                // The change of the technology requires to remove some of unrelated Tabs
                // During this action, wxNoteBook::RemovePage invoke wxEVT_NOTEBOOK_PAGE_CHANGED
                // and as a result a function select_active_page() is called fron Tab::OnActive()
                // But we don't need it. So, to avoid activation of the page, set m_active_page to NULL
                // till unusable Tabs will be deleted
                Page* tmp_page = m_active_page;
                m_active_page = nullptr;
                for (auto tab : wxGetApp().tabs_list) {
                    if (tab->type() == Preset::TYPE_PRINTER) { // Printer tab is shown every time
                        int cur_selection = wxGetApp().tab_panel()->GetSelection();
                        if (cur_selection != 0)
                            wxGetApp().tab_panel()->SetSelection(wxGetApp().tab_panel()->GetPageCount() - 1);
                        continue;
                    }
                    if (tab->supports_printer_technology(printer_technology))
                    {
#ifdef _MSW_DARK_MODE
                        if (!wxGetApp().tabs_as_menu()) {
                            std::string bmp_name = tab->type() == Slic3r::Preset::TYPE_FILAMENT      ? "spool" :
                                                   tab->type() == Slic3r::Preset::TYPE_SLA_MATERIAL  ? "" : "cog";
                            tab->Hide(); // #ys_WORKAROUND : Hide tab before inserting to avoid unwanted rendering of the tab
                            dynamic_cast<Notebook*>(wxGetApp().tab_panel())->InsertPage(wxGetApp().tab_panel()->FindPage(this), wxString(), tab, tab->title(), bmp_name);
                        }
                        else
#endif
                            wxGetApp().tab_panel()->InsertPage(wxGetApp().tab_panel()->FindPage(this), tab, tab->title(), "");
                        #ifdef __linux__ // the tabs apparently need to be explicitly shown on Linux (pull request #1563)
                            int page_id = wxGetApp().tab_panel()->FindPage(tab);
                            wxGetApp().tab_panel()->GetPage(page_id)->Show(true);
                        #endif // __linux__
                    }
                    else {
                        int page_id = wxGetApp().tab_panel()->FindPage(tab);
                        wxGetApp().tab_panel()->GetPage(page_id)->Show(false);
                        wxGetApp().tab_panel()->RemovePage(page_id);
                    }
                }
                static_cast<TabPrinter*>(this)->m_printer_technology = printer_technology;
                m_active_page = tmp_page;
#ifdef _MSW_DARK_MODE
                if (!wxGetApp().tabs_as_menu())
                    dynamic_cast<Notebook*>(wxGetApp().tab_panel())->SetPageImage(wxGetApp().tab_panel()->FindPage(this), printer_technology == ptFFF ? "printer" : "sla_printer");
#endif
            }
            //update the object config due to extruder count change
            DynamicPrintConfig& new_print_config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
            std::vector<std::string> new_variant_list = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionStrings>("printer_extruder_variant")->values;
            int new_extruder_count = wxGetApp().preset_bundle->get_printer_extruder_count();
            if (prev_extruder_count != new_extruder_count || prev_variant_list.size() != new_variant_list.size())
            {
                //process the object params here
                Model& model = wxGetApp().plater()->model();
                size_t num_objects = model.objects.size();
                for (int i = 0; i < num_objects; ++i) {
                    ModelObject* object = model.objects[i];
                    DynamicPrintConfig object_config = object->config.get();
                    if (!object_config.empty()) {
                        object_config.update_values_from_multi_to_multi_2(prev_variant_list, new_variant_list, new_print_config, print_options_with_variant);
                        object->config.assign_config(std::move(object_config));
                    }
                    for (ModelVolume* v : object->volumes) {
                        if (v->is_model_part() || v->is_region_modifier()) {
                            DynamicPrintConfig volume_config = v->config.get();
                            if (!volume_config.empty()) {
                                volume_config.update_values_from_multi_to_multi_2(prev_variant_list,new_variant_list,new_print_config, print_options_with_variant);
                                v->config.assign_config(std::move(volume_config));
                            }
                        }
                    }

                    for (auto &layer_config_it : object->layer_config_ranges) {
                        ModelConfig& layer_model_config = layer_config_it.second;
                        DynamicPrintConfig layer_config = layer_model_config.get();
                        if (!layer_config.empty()) {
                            layer_config.update_values_from_multi_to_multi_2(prev_variant_list,new_variant_list,new_print_config, print_options_with_variant);
                            layer_model_config.assign_config(std::move(layer_config));
                       }
                    }
                }
            }

            on_presets_changed();
            if (printer_technology == ptFFF) {
                static_cast<TabPrinter*>(this)->m_initial_extruders_count = static_cast<const ConfigOptionFloats*>(m_presets->get_selected_preset().config.option("nozzle_diameter"))->values.size(); //static_cast<TabPrinter*>(this)->m_extruders_count;
                const Preset* parent_preset = m_presets->get_selected_preset_parent();
                static_cast<TabPrinter*>(this)->m_sys_extruders_count = parent_preset == nullptr ? 0 :
                    static_cast<const ConfigOptionFloats*>(parent_preset->config.option("nozzle_diameter"))->values.size();
            }
        }
        else {
            on_presets_changed();
            if (m_type == Preset::TYPE_SLA_PRINT || m_type == Preset::TYPE_PRINT)
                update_frequently_changed_parameters();
        }
        m_opt_status_value = (m_presets->get_selected_preset_parent() ? osSystemValue : 0) | osInitValue;
        init_options_list();
        if (m_type == Preset::TYPE_PRINT) {
            for (auto tab : wxGetApp().model_tabs_list) {
                tab->init_options_list();
            }
        }
        update_visibility();
        update_changed_ui();
    }
#if 0
    );
#endif
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": exit");
}

//Regerenerate content of the page tree.
void Tab::rebuild_page_tree()
{
    // get label of the currently selected item
    auto sel_item = m_tabctrl->GetSelection();
    // BBS: fix new layout, record last select
    if (sel_item < 0)
        sel_item = m_last_select_item;
    const auto selected = sel_item >= 0 ? m_tabctrl->GetItemText(sel_item) : "";

    int item = -1;

    // Delete/Append events invoke wxEVT_TAB_SEL_CHANGED event.
    // To avoid redundant clear/activate functions call
    // suppress activate page before page_tree rebuilding
    m_disable_tree_sel_changed_event = true;

    int curr_item = 0;
    for (auto p : m_pages)
    {
        if (!p->get_show())
            continue;
        if (m_tabctrl->GetCount() <= curr_item) {
            m_tabctrl->AppendItem(translate_category(p->title(), m_type), p->iconID());
        } else {
            m_tabctrl->SetItemText(curr_item, translate_category(p->title(), m_type));
        }
        m_tabctrl->SetItemTextColour(curr_item, p->get_item_colour() == m_modified_label_clr ? p->get_item_colour() : StateColor(
                        std::make_pair(0x6B6B6C, (int) StateColor::NotChecked),
                        std::make_pair(p->get_item_colour(), (int) StateColor::Normal)));
        if (translate_category(p->title(), m_type) == selected)
            item = curr_item;
        curr_item++;
    }
    while (m_tabctrl->GetCount() > curr_item) {
        m_tabctrl->DeleteItem(m_tabctrl->GetCount() - 1);
    }

    // BBS: on mac, root is selected, this fix it
    m_tabctrl->Unselect();
    // BBS: not select on hide tab
    if (item == -1 && m_parent->is_active_and_shown_tab(this)) {
        // this is triggered on first load, so we don't disable the sel change event
        item = m_tabctrl->GetFirstVisibleItem();
    }
    // BBS: fix new layout, record last select
    if (sel_item == m_last_select_item)
        m_last_select_item = item;
    else
        m_last_select_item = 0;

    // allow activate page before selection of a page_tree item
    m_disable_tree_sel_changed_event = false;
    //BBS: GUI refactor
    if (item >= 0)
    {
        bool ret = update_current_page_in_background(item);
        //if m_active_page is changed in update_current_page_in_background
        //will just update the selected item of the treectrl
         if (m_parent->is_active_and_shown_tab(this)) // FIX: modify state not update
            m_tabctrl->SelectItem(item);
    }
    apply_sidebar_tree_style();
}

void Tab::update_btns_enabling()
{
    // we can delete any preset from the physical printer
    // and any user preset
    const Preset& preset = m_presets->get_edited_preset();
    if (m_btn_delete_preset)
        m_btn_delete_preset->Show((m_type == Preset::TYPE_PRINTER && m_preset_bundle->physical_printers.has_selection())
                                  || preset.can_overwrite());

    //if (m_btn_edit_ph_printer)
    //    m_btn_edit_ph_printer->SetToolTip( m_preset_bundle->physical_printers.has_selection() ?
    //                                       _L("Edit physical printer") : _L("Add physical printer"));
}

void Tab::update_preset_choice()
{
    if (m_presets_choice)
        m_presets_choice->update();
    update_btns_enabling();
}

// Called by the UI combo box when the user switches profiles, and also to delete the current profile.
// Select a preset by a name.If !defined(name), then the default preset is selected.
// If the current profile is modified, user is asked to save the changes.
bool Tab::select_preset(
    std::string preset_name, bool delete_current /*=false*/, const std::string &last_selected_ph_printer_name /* =""*/, bool force_select, bool force_no_transfer)
{
    BOOST_LOG_TRIVIAL(info) << boost::format("select preset, name %1%, delete_current %2%")
        %preset_name %delete_current;
    if (preset_name.empty()) {
        if (delete_current) {
            // Find an alternate preset to be selected after the current preset is deleted.
            const std::deque<Preset> &presets 		= m_presets->get_presets();
            size_t    				  idx_current   = m_presets->get_idx_selected();
            // Find the next visible preset.
            preset_name = presets[idx_current].inherits();
            if (preset_name.empty()) {
                size_t 				      idx_new       = idx_current + 1;
                if (idx_new < presets.size())
                    for (; idx_new < presets.size() && ! presets[idx_new].is_visible; ++ idx_new) ;
                if (idx_new == presets.size())
                    for (idx_new = idx_current - 1; idx_new > 0 && ! presets[idx_new].is_visible; -- idx_new);
                preset_name = presets[idx_new].name;
                BOOST_LOG_TRIVIAL(info) << boost::format("cause by delete current ,choose the next visible, idx %1%, name %2%")
                                            %idx_new %preset_name;
            } else {
                BOOST_LOG_TRIVIAL(info) << boost::format("cause by delete current ,choose base, name %1%") % preset_name;
            }
        } else {
            //BBS select first visible item first
            const std::deque<Preset> &presets 		= this->m_presets->get_presets();
            size_t 				      idx_new = 0;
            if (idx_new < presets.size())
                for (; idx_new < presets.size() && ! presets[idx_new].is_visible; ++ idx_new) ;
            preset_name = presets[idx_new].name;
            if (idx_new == presets.size()) {
                // If no name is provided, select the "-- default --" preset.
                preset_name = m_presets->default_preset().name;
            }
            BOOST_LOG_TRIVIAL(info) << boost::format("not cause by delete current ,choose the first visible, idx %1%, name %2%")
                                        %idx_new %preset_name;
        }
    }
    //BBS: add project embedded preset logic and refine is_external
    assert(! delete_current || (m_presets->get_edited_preset().name != preset_name && (m_presets->get_edited_preset().is_user() || m_presets->get_edited_preset().is_project_embedded)));
    //assert(! delete_current || (m_presets->get_edited_preset().name != preset_name && m_presets->get_edited_preset().is_user()));
    bool current_dirty = ! delete_current && m_presets->current_is_dirty();
    bool print_tab     = m_presets->type() == Preset::TYPE_PRINT || m_presets->type() == Preset::TYPE_SLA_PRINT;
    bool printer_tab   = m_presets->type() == Preset::TYPE_PRINTER;
    bool canceled      = false;
    bool no_transfer = !can_transfer_changes_to(preset_name);
    bool technology_changed = false;
    m_dependent_tabs.clear();

    if (force_no_transfer) {
        no_transfer = true;
    }
    if (current_dirty && ! may_discard_current_dirty_preset(nullptr, preset_name, no_transfer) && !force_select) {
        canceled = true;
        BOOST_LOG_TRIVIAL(info) << boost::format("current dirty and cancelled");
    } else if (print_tab) {
        // Before switching the print profile to a new one, verify, whether the currently active filament or SLA material
        // are compatible with the new print.
        // If it is not compatible and the current filament or SLA material are dirty, let user decide
        // whether to discard the changes or keep the current print selection.
        PresetWithVendorProfile printer_profile = m_preset_bundle->printers.get_edited_preset_with_vendor_profile();
        PrinterTechnology  printer_technology = printer_profile.preset.printer_technology();
        PresetCollection  &dependent = (printer_technology == ptFFF) ? m_preset_bundle->filaments : m_preset_bundle->sla_materials;
        bool 			   old_preset_dirty = dependent.current_is_dirty();
        bool 			   new_preset_compatible = is_compatible_with_print(dependent.get_edited_preset_with_vendor_profile(),
        	m_presets->get_preset_with_vendor_profile(*m_presets->find_preset(preset_name, true)), printer_profile);
        if (! canceled)
            canceled = old_preset_dirty && ! may_discard_current_dirty_preset(&dependent, preset_name) && ! new_preset_compatible && !force_select;
        if (! canceled) {
            // The preset will be switched to a different, compatible preset, or the '-- default --'.
            m_dependent_tabs.emplace_back((printer_technology == ptFFF) ? Preset::Type::TYPE_FILAMENT : Preset::Type::TYPE_SLA_MATERIAL);
            if (old_preset_dirty && ! new_preset_compatible)
                dependent.discard_current_changes();
        }
        BOOST_LOG_TRIVIAL(info) << boost::format("select process, new_preset_compatible %1%, old_preset_dirty %2%, cancelled %3%")
            %new_preset_compatible %old_preset_dirty % canceled;
    } else if (printer_tab) {
        // Before switching the printer to a new one, verify, whether the currently active print and filament
        // are compatible with the new printer.
        // If they are not compatible and the current print or filament are dirty, let user decide
        // whether to discard the changes or keep the current printer selection.
        //
        // With the introduction of the SLA printer types, we need to support switching between
        // the FFF and SLA printers.
        const Preset 		&new_printer_preset     = *m_presets->find_preset(preset_name, true);
		const PresetWithVendorProfile new_printer_preset_with_vendor_profile = m_presets->get_preset_with_vendor_profile(new_printer_preset);
        PrinterTechnology    old_printer_technology = m_presets->get_edited_preset().printer_technology();
        PrinterTechnology    new_printer_technology = new_printer_preset.printer_technology();
        if (new_printer_technology == ptSLA && old_printer_technology == ptFFF && !wxGetApp().may_switch_to_SLA_preset(_omitL("New printer preset selected")))
            canceled = true;
        else {
            struct PresetUpdate {
                Preset::Type         tab_type;
                PresetCollection 	*presets;
                PrinterTechnology    technology;
                bool    	         old_preset_dirty;
                bool         	     new_preset_compatible;
            };
            std::vector<PresetUpdate> updates = {
                { Preset::Type::TYPE_PRINT,         &m_preset_bundle->prints,       ptFFF },
                //{ Preset::Type::TYPE_SLA_PRINT,     &m_preset_bundle->sla_prints,   ptSLA },
                { Preset::Type::TYPE_FILAMENT,      &m_preset_bundle->filaments,    ptFFF },
                //{ Preset::Type::TYPE_SLA_MATERIAL,  &m_preset_bundle->sla_materials,ptSLA }
            };
            Preset *to_be_selected = m_presets->find_preset(preset_name, false, true);
            ConfigOptionStrings* cur_opt2 = dynamic_cast <ConfigOptionStrings *>(m_presets->get_edited_preset().config.option("printer_extruder_variant"));
            ConfigOptionStrings* to_select_opt2 = dynamic_cast <ConfigOptionStrings *>(to_be_selected->config.option("printer_extruder_variant"));
            bool no_transfer_variant = cur_opt2->values != to_select_opt2->values;
            for (PresetUpdate &pu : updates) {
                pu.old_preset_dirty = (old_printer_technology == pu.technology) && pu.presets->current_is_dirty();
                pu.new_preset_compatible = (new_printer_technology == pu.technology) && is_compatible_with_printer(pu.presets->get_edited_preset_with_vendor_profile(), new_printer_preset_with_vendor_profile);
                if (!canceled)
                    canceled = pu.old_preset_dirty && !may_discard_current_dirty_preset(pu.presets, preset_name, false, no_transfer_variant) && !pu.new_preset_compatible && !force_select;
            }
            if (!canceled) {
                for (PresetUpdate &pu : updates) {
                    // The preset will be switched to a different, compatible preset, or the '-- default --'.
                    if (pu.technology == new_printer_technology)
                        m_dependent_tabs.emplace_back(pu.tab_type);
                    if (pu.old_preset_dirty && !pu.new_preset_compatible)
                        pu.presets->discard_current_changes();
                }
            }
        }
        if (! canceled)
        	technology_changed = old_printer_technology != new_printer_technology;

        BOOST_LOG_TRIVIAL(info) << boost::format("select machine, technology_changed %1%, canceled %2%")
                %technology_changed  % canceled;
    }

    BOOST_LOG_TRIVIAL(info) << boost::format("before delete action, canceled %1%, delete_current %2%") %canceled %delete_current;
    bool        delete_third_printer = false;
    std::deque<Preset> filament_presets;
    std::deque<Preset> process_presets;
    if (! canceled && delete_current) {
        // Delete the file and select some other reasonable preset.
        // It does not matter which preset will be made active as the preset will be re-selected from the preset_name variable.
        // The 'external' presets will only be removed from the preset list, their files will not be deleted.
        try {
            //BBS delete preset
            Preset &current_preset = m_presets->get_selected_preset();

            // A custom printer takes the filament and process presets made for it alone with it
            if (m_preset_bundle && m_presets->get_preset_base(current_preset) == &current_preset && printer_tab && !current_preset.is_system && !current_preset.is_from_bundle()) {
                delete_third_printer = true;
                auto collect = [&current_preset](const PresetCollection &presets, std::deque<Preset> &collected) {
                    for (const Preset *preset : presets.get_user_presets_for_printer(current_preset.name)) {
                        if (preset->inherits() != "")
                            collected.push_front(*preset);
                        else
                            collected.push_back(*preset);
                    }
                };
                collect(m_preset_bundle->filaments, filament_presets);
                collect(m_preset_bundle->prints, process_presets);
            }
            wxGetApp().delete_preset_from_cloud(current_preset);
            BOOST_LOG_TRIVIAL(info) << "delete preset = " << current_preset.name << ", setting_id = " << current_preset.setting_id;
            BOOST_LOG_TRIVIAL(info) << boost::format("will delete current preset...");
            m_presets->delete_current_preset();
        } catch (const std::exception & ex) {
            //FIXME add some error reporting!
            canceled = true;
            BOOST_LOG_TRIVIAL(info) << boost::format("found exception when delete: %1%") %ex.what();
        }
    }

    if (canceled) {
        BOOST_LOG_TRIVIAL(info) << boost::format("canceled delete, update ui...");
        if (m_type == Preset::TYPE_PRINTER) {
            if (!last_selected_ph_printer_name.empty() &&
                m_presets->get_edited_preset().name == PhysicalPrinter::get_preset_name(last_selected_ph_printer_name)) {
                // If preset selection was canceled and previously was selected physical printer, we should select it back
                m_preset_bundle->physical_printers.select_printer(last_selected_ph_printer_name);
            }
            if (m_preset_bundle->physical_printers.has_selection()) {
                // If preset selection was canceled and physical printer was selected
                // we must disable selection marker for the physical printers
                m_preset_bundle->physical_printers.unselect_printer();
            }
        }

        update_tab_ui();

        // Trigger the on_presets_changed event so that we also restore the previous value in the plater selector,
        // if this action was initiated from the plater.
        on_presets_changed();
    } else {
        BOOST_LOG_TRIVIAL(info) << boost::format("successfully delete, will update compatibility");
        if (current_dirty)
            m_presets->discard_current_changes();

        const bool is_selected = m_presets->select_preset_by_name(preset_name, false) || delete_current;
        assert(m_presets->get_edited_preset().name == preset_name || ! is_selected);
        // Mark the print & filament enabled if they are compatible with the currently selected preset.
        // The following method should not discard changes of current print or filament presets on change of a printer profile,
        // if they are compatible with the current printer.
        auto update_compatible_type = [delete_current](bool technology_changed, bool on_page, bool show_incompatible_presets) {
        	return (delete_current || technology_changed) ? PresetSelectCompatibleType::Always :
        	       on_page                                ? PresetSelectCompatibleType::Never  :
        	       show_incompatible_presets              ? PresetSelectCompatibleType::OnlyIfWasCompatible : PresetSelectCompatibleType::Always;
        };
        if (current_dirty || delete_current || print_tab || printer_tab)
            m_preset_bundle->update_compatible(
            	update_compatible_type(technology_changed, print_tab,   (print_tab ? this : wxGetApp().get_tab(Preset::TYPE_PRINT))->m_show_incompatible_presets),
            	update_compatible_type(technology_changed, false, 		wxGetApp().get_tab(Preset::TYPE_FILAMENT)->m_show_incompatible_presets));
        // Initialize the UI from the current preset.
        if (printer_tab)
            static_cast<TabPrinter*>(this)->update_pages();

        if (! is_selected && printer_tab)
        {
            /* There is a case, when :
             * after Config Wizard applying we try to select previously selected preset, but
             * in a current configuration this one:
             *  1. doesn't exist now,
             *  2. have another printer_technology
             * So, it is necessary to update list of dependent tabs
             * to the corresponding printer_technology
             */
            const PrinterTechnology printer_technology = m_presets->get_edited_preset().printer_technology();
            if (printer_technology == ptFFF && m_dependent_tabs.front() != Preset::Type::TYPE_PRINT)
                m_dependent_tabs = { Preset::Type::TYPE_PRINT, Preset::Type::TYPE_FILAMENT };
            else if (printer_technology == ptSLA && m_dependent_tabs.front() != Preset::Type::TYPE_SLA_PRINT)
                m_dependent_tabs = { Preset::Type::TYPE_SLA_PRINT, Preset::Type::TYPE_SLA_MATERIAL };
        }

        // check if there is something in the cache to move to the new selected preset
        apply_config_from_cache();

        // Orca: update presets for the selected printer
        if (m_type == Preset::TYPE_PRINTER && wxGetApp().app_config->get_bool("remember_printer_config")) {
            m_preset_bundle->update_selections(*wxGetApp().app_config);
            const size_t filament_count = m_preset_bundle->filament_presets.size();
            wxGetApp().plater()->sidebar().on_filament_count_change(filament_count);
            // Model paint and filament assignments past the new count must survive, so switching back restores them.
            PartPlateList &plate_list = wxGetApp().plater()->get_partplate_list();
            plate_list.set_filament_count(filament_count);
            for (int i = 0; i < plate_list.get_plate_count(); ++i)
                plate_list.get_plate(i)->update_first_layer_print_sequence(filament_count);
        }
        load_current_preset();

        // Wait for the settings dialog to close; its edits are still provisional.
        if (printer_tab && is_selected) {
            Plater *plater = wxGetApp().plater();
            ParamsDialog *dialog = wxGetApp().params_dialog();
            if (plater && !plater->is_loading_project() &&
                (!dialog || !dialog->IsShown()))
                plater->normalize_bed_types(false);
        }

        {
            Slic3r::LifecycleEventContext ctx;
            ctx.name = preset_name;
            ctx.code = Slic3r::LifecycleEvtCode::Ok;
            switch (m_type) {
            case Preset::TYPE_PRINT:        ctx.msg = "print"; break;
            case Preset::TYPE_SLA_PRINT:    ctx.msg = "sla_print"; break;
            case Preset::TYPE_FILAMENT:     ctx.msg = "filament"; break;
            case Preset::TYPE_SLA_MATERIAL: ctx.msg = "sla_material"; break;
            case Preset::TYPE_PRINTER:      ctx.msg = "printer"; break;
            default: break;
            }
            Slic3r::fire_lifecycle_event(Slic3r::LifecycleEvent::PresetSelected, ctx);
        }

        if (delete_third_printer) {
            // The presets were collected from the account loaded now. If another account's presets load
            // before this runs, its same-named presets must not be deleted, nor these queued under it.
            const uint64_t preset_session = wxGetApp().user_preset_session();
            wxGetApp().CallAfter([filament_presets, process_presets, preset_session]() {
                if (wxGetApp().user_preset_session() != preset_session) {
                    BOOST_LOG_TRIVIAL(info) << "account changed before the presets of the deleted printer were removed; skipping";
                    return;
                }
                PresetBundle *preset_bundle     = wxGetApp().preset_bundle;
                std::string   old_filament_name = preset_bundle->filaments.get_edited_preset().name;
                std::string   old_process_name  = preset_bundle->prints.get_edited_preset().name;

                for (const Preset &preset : filament_presets) {
                    wxGetApp().delete_preset_from_cloud(preset);
                    BOOST_LOG_TRIVIAL(info) << "delete filament preset = " << preset.name << ", setting_id = " << preset.setting_id;
                    preset_bundle->filaments.delete_preset(preset.name);
                }

                for (const Preset &preset : process_presets) {
                    wxGetApp().delete_preset_from_cloud(preset);
                    BOOST_LOG_TRIVIAL(info) << "delete print preset = " << preset.name << ", setting_id = " << preset.setting_id;
                    preset_bundle->prints.delete_preset(preset.name);
                }

                preset_bundle->update_compatible(PresetSelectCompatibleType::Always);
                preset_bundle->filaments.select_preset_by_name(old_filament_name, true);
                preset_bundle->prints.select_preset_by_name(old_process_name, true);
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " old filament name is:" << old_filament_name << " old process name is: " << old_process_name;

            });
        }

    }

    if (technology_changed)
        wxGetApp().mainframe->technology_changed();
    BOOST_LOG_TRIVIAL(info) << boost::format("select preset, exit");

    return !canceled;
}

bool Tab::can_transfer_changes_to(const std::string& preset_name) const
{
    if (m_presets->type() == Preset::TYPE_PRINTER)
        return false;
    if (m_presets->type() != Preset::TYPE_FILAMENT || preset_name.empty())
        return true;
    const Preset* to_be_selected = m_presets->find_preset(preset_name, false, true);
    if (to_be_selected == nullptr)
        return true;
    const auto first_type = [](const Preset& preset) {
        const auto* opt = dynamic_cast<const ConfigOptionStrings*>(preset.config.option("filament_type"));
        return opt != nullptr && !opt->values.empty() ? opt->values[0] : std::string();
    };
    return first_type(m_presets->get_edited_preset()) == first_type(*to_be_selected);
}

std::vector<std::string> listed_dirty_options(const PresetCollection& presets)
{
    Search::SettingsIndex& index = wxGetApp().sidebar().settings_index();
    index.sort_options_by_key();
    std::vector<std::string> listed;
    for (const std::string& opt_key : presets.current_dirty_options(true)) {
        int variant_index = -2;
        index.get_option(opt_key, presets.type(), variant_index);
        if (variant_index != -2)
            listed.push_back(opt_key);
    }
    index.sort_options_by_label();
    return listed;
}

// If the current preset is dirty, the user is asked whether the changes may be discarded.
// if the current preset was not dirty, or the user agreed to discard the changes, 1 is returned.
bool Tab::may_discard_current_dirty_preset(PresetCollection *presets /*= nullptr*/, const std::string &new_printer_name /*= ""*/, bool no_transfer, bool no_transfer_variant)
{
    if (presets == nullptr) presets = m_presets;

    // An answer given ahead: Discard leaves the changes to the callers, as the dialog's Discard does, and
    // Transfer moves everything the dialog would list, but only where the dialog offers Transfer.
    if (m_dirty_preset_answer == DirtyPresetAnswer::Discard)
        return true;
    if (m_dirty_preset_answer == DirtyPresetAnswer::Transfer) {
        if (no_transfer || new_printer_name.empty())
            return false;
        transfer_dirty_options(presets, listed_dirty_options(*presets), no_transfer, no_transfer_variant);
        return true;
    }

    UnsavedChangesDialog dlg(m_type, presets, new_printer_name, no_transfer);
    if (dlg.ShowModal() == wxID_CANCEL)
        return false;

    if (dlg.save_preset())  // save selected changes
    {
        const std::vector<std::string>& unselected_options = dlg.get_unselected_options(presets->type());
        const std::string& name = dlg.get_preset_name();
        //BBS: add project embedded preset relate logic
        bool save_to_project = dlg.get_save_to_project_option();

        if (m_type == presets->type()) // save changes for the current preset from this tab
        {
            // revert unselected options to the old values
            DynamicPrintConfig config_before_revert = presets->get_edited_preset().config;
            presets->get_edited_preset().config.apply_only(presets->get_selected_preset().config, unselected_options);
            //BBS: add project embedded preset relate logic
            // A cancelled save (no name, unresolved-plugin warning, temperature check) must leave the
            // edited preset and the pending switch untouched. UnsavedChangesDialog::save already ran
            // the plugin warning for the selected presets, so do not ask again.
            if (!save_preset(name, false, save_to_project, false, "", true)) {
                presets->get_edited_preset().config = std::move(config_before_revert);
                return false;
            }
            //save_preset(name);
        }
        else
        {
            //BBS: add project embedded preset relate logic
            m_preset_bundle->save_changes_for_preset(name, presets->type(), unselected_options, save_to_project);
            //m_preset_bundle->save_changes_for_preset(name, presets->type(), unselected_options);

            // If filament preset is saved for multi-material printer preset,
            // there are cases when filament comboboxs are updated for old (non-modified) colors,
            // but in full_config a filament_colors option aren't.
            if (presets->type() == Preset::TYPE_FILAMENT && wxGetApp().extruders_edited_cnt() > 1)
                wxGetApp().plater()->force_filament_colors_update();
        }
    }
    else if (dlg.transfer_changes()) // move selected changes
        transfer_dirty_options(presets, dlg.get_selected_options(), no_transfer, no_transfer_variant);

    return true;
}

void Tab::transfer_dirty_options(PresetCollection* presets, std::vector<std::string> selected_options, bool no_transfer, bool no_transfer_variant)
{
    if (!no_transfer && no_transfer_variant) {
        auto & options_list = wxGetApp().get_tab(presets->type())->m_options_list;
        bool has_variants = false;
        for (auto &opt : selected_options) {
            if (auto n = opt.find('#'); n != std::string::npos) {
                auto iter = options_list.lower_bound(opt.substr(0, n));
                if (iter == options_list.end() || opt.compare(0, n, iter->first)) {
                    has_variants = true;
                    opt.clear();
                }
            }
        }
        if (has_variants) {
            // Only a person is told; a caller that answered ahead reads what was dropped from the presets.
            if (m_dirty_preset_answer == DirtyPresetAnswer::Ask) {
                auto msg = _L("Switching to a printer with different extruder types or numbers will discard or reset changes to extruder or multi-nozzle-related parameters.");
                MessageDialog(wxGetApp().plater(), msg, _L("Use Modified Value"), wxOK | wxICON_WARNING).ShowModal();
            }
            selected_options.erase(std::remove(selected_options.begin(), selected_options.end(), ""), selected_options.end());
        }
    }

    if (m_type == presets->type()) // move changes for the current preset from this tab
    {
        if (m_type == Preset::TYPE_PRINTER) {
            auto it = std::find(selected_options.begin(), selected_options.end(), "extruders_count");
            if (it != selected_options.end()) {
                // erase "extruders_count" option from the list
                selected_options.erase(it);
                // cache the extruders count
                static_cast<TabPrinter*>(this)->cache_extruder_cnt();
            }
        }

        // copy selected options to the cache from edited preset
        cache_config_diff(selected_options);
    }
    else
        wxGetApp().get_tab(presets->type())->cache_config_diff(selected_options);
}

void Tab::clear_pages()
{
    // invalidated highlighter, if any exists
    m_highlighter.invalidate();
    // clear pages from the controlls
    for (auto p : m_pages)
        p->clear();
    //BBS: clear page in Parent
    //m_page_sizer->Clear(true);
    m_parent->clear_page();

    // nulling pointers
    m_parent_preset_description_line = nullptr;
    m_detach_preset_btn = nullptr;

    m_compatible_printers.checkbox  = nullptr;
    m_compatible_printers.btn       = nullptr;

    m_compatible_prints.checkbox    = nullptr;
    m_compatible_prints.btn         = nullptr;
}

//BBS: GUI refactor: unselect current item
void Tab::unselect_tree_item()
{
    // BBS: bold selection
    const auto sel_item = m_tabctrl->GetSelection();
    m_last_select_item = sel_item;
    if (sel_item != -1)
        m_tabctrl->SetItemBold(sel_item, false);
    m_tabctrl->Unselect();
    m_active_page = nullptr;
}

// BBS: open/close this tab
void Tab::set_expanded(bool value)
{
    if (value) {
        if (m_presets_choice)
            m_main_sizer->Show(m_presets_choice);
        m_main_sizer->Show(m_tabctrl);
    }
    else {
        m_active_page = NULL;
        if (m_presets_choice)
            m_main_sizer->Hide(m_presets_choice);
        m_main_sizer->Hide(m_tabctrl);
    }
}

// BBS: new layout
void Tab::restore_last_select_item()
{
    auto item = m_last_select_item;
    if (item == -1)
        item = m_tabctrl->GetFirstVisibleItem();
    m_tabctrl->SelectItem(item);
}

bool Tab::page_build_pending() const
{
    return m_active_page != nullptr && (m_active_page->build_pending() || m_active_page->visibility_pending());
}

bool Tab::page_build_step()
{
    if (m_active_page == nullptr)
        return false;
    if (m_active_page->build_pending())
        m_active_page->build_step(m_mode);
    else
        m_active_page->update_visibility(m_mode, true);
    return page_build_pending();
}

void Tab::update_description_lines()
{
    if (m_active_page && m_active_page->title() == "Dependencies" && m_parent_preset_description_line)
        update_preset_description_line();
}

void Tab::activate_selected_page(std::function<void()> throw_if_canceled)
{
    if (!m_active_page)
        return;

#ifdef __WXGTK__
    // Builds the page off screen, since GTK crashes when it desensitizes a multiline text view
    // that was built on screen and hidden before its first size allocation.
    const bool hide_view = m_active_page->build_pending() && m_page_view->IsShown();
    if (hide_view)
        m_page_view->Hide();
    ScopeGuard show_view([this, hide_view] { if (hide_view) m_page_view->Show(); });
#endif
    m_active_page->activate(m_mode, throw_if_canceled);
    // A page built after the dialog gated its rows starts with its fields disabled; the dialog
    // re-enables the checked rows' fields through m_on_rules_applied below.
    if (m_publish_host && !m_publish_fields_enabled)
        for (const ConfigOptionsGroupShp &group : m_active_page->m_optgroups)
            group->disable();
    update_changed_ui();
    update_description_lines();
    if (m_active_page && !(m_active_page->title() == "Dependencies"))
        toggle_options();
    m_active_page->update_visibility(m_mode, true); // for taggle line
    // The Tab rewrote its lines' visibility; a hosted dialog re-applies its own filter on top.
    notify_rules_applied();
}

//BBS: GUI refactor
bool Tab::update_current_page_in_background(int& item)
{
    Page* page = nullptr;

    const auto selection = item >= 0 ? m_tabctrl->GetItemText(item) : "";
    for (auto p : m_pages)
        if (translate_category(p->title(), m_type) == selection)
        {
            page = p.get();
            break;
        }

    if (page == nullptr || m_active_page == page)
        return false;

    bool active_tab = false;
    // A publish host is the only tab its panel shows, so it is always treated as active.
    if (m_publish_host)
        active_tab = true;
    else if (wxGetApp().mainframe != nullptr && wxGetApp().mainframe->is_active_and_shown_tab(m_parent))
        active_tab = true;

    if (!active_tab || (!m_publish_host && !m_parent->is_active_and_shown_tab((wxPanel*)this)))
    {
        m_is_nonsys_values = page->m_is_nonsys_values;
        m_is_modified_values = page->m_is_modified_values;
        // BBS: not need active
        // m_active_page = page;

        // invalidated highlighter, if any exists
        m_highlighter.invalidate();

        // clear pages from the controlls
        // BBS: fix after new layout, clear page in backgroud
        for (auto p : m_pages)
            p->clear();
        if (m_parent->is_active_and_shown_tab((wxPanel*)this))
            m_parent->clear_page();

        update_undo_buttons();

        // BBS: this is not used, because we not SelectItem in background
        //todo: update selected item of tree_ctrl
        // wxTreeItemData item_data;
        // m_tabctrl->SetItemData(item, &item_data);

        return false;
    }

    return true;
}

//BBS: GUI refactor
bool Tab::tree_sel_change_delayed(wxCommandEvent& event)
{
    // The issue apparently manifests when Show()ing a window with overlay scrollbars while the UI is frozen. For this reason,
    // we will Thaw the UI prematurely on Linux. This means destroing the no_updates object prematurely.
#ifdef __linux__
    std::unique_ptr<wxWindowUpdateLocker> no_updates(new wxWindowUpdateLocker(this));
#else
    /* On Windows we use DoubleBuffering during rendering,
     * so on Window is no needed to call a Freeze/Thaw functions.
     * But under OSX (builds compiled with MacOSX10.14.sdk) wxStaticBitmap rendering is broken without Freeze/Thaw call.
     */
//#ifdef __WXOSX__  // Use Freeze/Thaw to avoid flickering during clear/activate new page
//    wxWindowUpdateLocker noUpdates(this);
//#endif
#endif

    //BBS: GUI refactor
    Page* page = nullptr;
    const auto sel_item = m_tabctrl->GetSelection();
    // BBS: bold selection
    //OutputDebugStringA("tree_sel_change_delayed ");
    //OutputDebugStringA(m_title.c_str());
    m_tabctrl->SetItemBold(sel_item, true);
    const auto selection = sel_item >= 0 ? m_tabctrl->GetItemText(sel_item) : "";
    //OutputDebugString(selection);
    //OutputDebugStringA("\n");
    for (auto p : m_pages)
        if (translate_category(p->title(), m_type) == selection)
        {
            page = p.get();
            m_is_nonsys_values = page->m_is_nonsys_values;
            m_is_modified_values = page->m_is_modified_values;
            break;
        }

    //BBS: GUI refactor
    if (page == nullptr)
    {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format("can not find page with current selection %1%\n") % selection;
        return false;
    }
    void* item_data = m_tabctrl->GetItemData(sel_item);
    if (item_data)
    {
        //from update_current_page_in_background in not active tab
        m_tabctrl->SetItemData(sel_item, NULL);
        return false;
    }

    if (!m_parent->is_active_and_shown_tab((wxPanel*)this))
    {
        Tab* current_tab = dynamic_cast<Tab*>(m_parent->get_current_tab());

        m_page_view->Freeze();

        if (current_tab)
        {
            current_tab->clear_pages();
            current_tab->unselect_tree_item();
        }
        m_active_page = page;
        // BBS: not changed
        // update_undo_buttons();
        this->OnActivate();
        m_parent->set_active_tab(this);
        update_variant_sizer_visibility();

        m_page_view->Thaw();
        return false;
    }

    //process logic in the same tab when select treeCtrlItem
    if (m_active_page == page)
        return false;

    m_active_page = page;
    update_variant_sizer_visibility();

    auto throw_if_canceled = std::function<void()>([this](){
#ifdef WIN32
            //BBS: GUI refactor
            //TODO: remove this call currently, after refactor, there is Paint event in the queue
            //this call will cause OnPaint immediately, which will cause crash
            //wxCheckForInterrupt(m_tabctrl);
            if (m_page_switch_planned)
                throw UIBuildCanceled();
#else // WIN32
            (void)this; // silence warning
#endif
        });

    try {
        m_page_view->Freeze();
        // clear pages from the controls
        clear_pages();
        throw_if_canceled();

        //BBS: GUI refactor
        if (m_publish_host || (wxGetApp().mainframe!=nullptr && wxGetApp().mainframe->is_active_and_shown_tab(m_parent)))
            activate_selected_page(throw_if_canceled);

        #ifdef __linux__
            no_updates.reset(nullptr);
        #endif

        // BBS: not changed
        // update_undo_buttons();
        throw_if_canceled();

        //BBS: GUI refactor
        //m_hsizer->Layout();
        m_parent->Layout();
        throw_if_canceled();
        // Refresh();

        m_page_view->Thaw();
    } catch (const UIBuildCanceled&) {
	    if (m_active_page)
		    m_active_page->clear();
        m_page_view->Thaw();
        return true;
    }

    return false;
}

void Tab::OnKeyDown(wxKeyEvent& event)
{
    if (event.GetKeyCode() == WXK_TAB)
        m_tabctrl->Navigate(event.ShiftDown() ? wxNavigationKeyEvent::IsBackward : wxNavigationKeyEvent::IsForward);
    else
        event.Skip();
}

void Tab::compare_preset()
{
    DiffPresetDialog::ensure()->show(m_type);
}

void Tab::transfer_options(const std::string &name_from, const std::string &name_to, std::vector<std::string> options)
{
    if (options.empty())
        return;

    Preset* preset_from = m_presets->find_preset(name_from);
    Preset* preset_to = m_presets->find_preset(name_to);

    if (m_type == Preset::TYPE_PRINTER) {
         auto it = std::find(options.begin(), options.end(), "extruders_count");
         if (it != options.end()) {
             // erase "extruders_count" option from the list
             options.erase(it);
             // cache the extruders count
             static_cast<TabPrinter*>(this)->cache_extruder_cnt(&preset_from->config);
         }
    }
    cache_config_diff(options, &preset_from->config);

    if (name_to != m_presets->get_edited_preset().name )
        select_preset(preset_to->name);

    apply_config_from_cache();
    load_current_preset();
}

// Save the current preset into file.
// This removes the "dirty" flag of the preset, possibly creates a new preset under a new name,
// and activates the new preset.
// Wizard calls save_preset with a name "My Settings", otherwise no name is provided and this method
// opens a Slic3r::GUI::SavePresetDialog dialog.
//BBS: add project embedded preset relate logic
bool Tab::save_preset(std::string name /*= ""*/, bool detach, bool save_to_project, bool from_input, std::string input_name, bool plugin_warning_confirmed )
{
    // ORCA: Validate before opening any save-name UI for filament presets.
    if (!validate_filament_temperature_pairs())
        return false;

    // A plugin-backed setting whose plugin is unavailable here loses its "name;uuid;capability"
    // reference when the preset is written. Ask before any save-name UI: accepting that dialog can
    // already delete an overwritten preset, so a Cancel here must happen before it. A caller that
    // came through UnsavedChangesDialog (which already warned for the selected presets) skips it.
    if (!plugin_warning_confirmed &&
        !confirm_save_with_unresolved_plugins(parent(), m_presets->get_edited_preset().config, SaveSubject::Preset))
        return false;

    // since buttons(and choices too) don't get focus on Mac, we set focus manually
    // to the treectrl so that the EVT_* events are fired for the input field having
    // focus currently.is there anything better than this ?
//!	m_tabctrl->OnSetFocus();
    if (from_input) {
        SavePresetDialog dlg(m_parent, m_type, m_mode, detach ? _u8L("Detached") : "");
        dlg.Show(false);
        dlg.input_name_from_other(input_name);
        wxCommandEvent evt(wxEVT_TEXT, GetId());
        dlg.GetEventHandler()->ProcessEvent(evt);
        dlg.confirm_from_other();
        name = input_name;
        detach = dlg.get_detach_value(m_type);
    }

    if (name.empty()) {
        SavePresetDialog dlg(m_parent, m_type, m_mode, detach ? _u8L("Detached") : "");
        if (!m_just_edit) {
            if (dlg.ShowModal() != wxID_OK)
                return false;
        }
        name = dlg.get_name();
        //BBS: add project embedded preset relate logic
        save_to_project = dlg.get_save_to_project_selection(m_type);
        detach          = dlg.get_detach_value(m_type);
    }

    //BBS record current preset name
    Preset& edited_preset = m_presets->get_edited_preset();
    std::string curr_preset_name = edited_preset.name;

    bool exist_preset = false;
    Preset* new_preset = m_presets->find_preset(name, false);
    if (new_preset) {
        exist_preset = true;
    }
    // Saving under the name of another existing preset replaces it with a preset made afresh, as a new name does.
    const bool made_afresh = !exist_preset || name != curr_preset_name;

    // Orca: check if compatible_printers exists and is not empty, set it to the current printer if it is empty
    // Ensures that custom filaments based on system are not accidentally allowed for all printers
    // Can still be set for all after creation
    if (m_presets->type() == Preset::TYPE_FILAMENT && made_afresh && edited_preset.is_system) {
        Preset* _curr_printer = const_cast<Preset*>(&wxGetApp().preset_bundle->printers.get_selected_preset_base());
        ConfigOptionStrings* compatible_printers = m_config->option<ConfigOptionStrings>("compatible_printers");
        if (nullptr != _curr_printer && compatible_printers && compatible_printers->values.empty())
            compatible_printers->values.push_back(_curr_printer->name);
    }

    // Save the preset into Slic3r::data_dir / presets / section_name / preset_name.json
    m_presets->save_current_preset(name, detach, save_to_project, nullptr);

    //BBS create new settings
    new_preset = m_presets->find_preset(name, false, true);
    //Preset* preset = &m_presets.preset(it - m_presets.begin(), true);
    if (!new_preset) {
        BOOST_LOG_TRIVIAL(info) << "create new preset failed";
        return false;
    }

    // set sync_info for sync service
    if (exist_preset) {
        new_preset->sync_info = "update";
        BOOST_LOG_TRIVIAL(info) << "sync_preset: update preset = " << new_preset->name;
    }
    else {
        new_preset->sync_info = "create";
        if (wxGetApp().is_user_login())
            new_preset->user_id = wxGetApp().getAgent()->get_user_id();
        BOOST_LOG_TRIVIAL(info) << "sync_preset: create preset = " << new_preset->name;
    }
    new_preset->save_info();

    // Mark the print & filament enabled if they are compatible with the currently selected preset.
    // If saving the preset changes compatibility with other presets, keep the now incompatible dependent presets selected, however with a "red flag" icon showing that they are no more compatible.
    m_preset_bundle->update_compatible(PresetSelectCompatibleType::Never);
    // Add the new item into the UI component, remove dirty flags and activate the saved item.
    update_tab_ui();

    // Update the selection boxes at the plater.
    on_presets_changed();

    //BBS if create a new prset name, preset changed from preset name to new preset name
    if (made_afresh) {
        wxGetApp().plater()->sidebar().update_presets_from_to(m_type, curr_preset_name, new_preset->name);
    }

    // If current profile is saved, "delete preset" button have to be enabled
    m_btn_delete_preset->Show();
    m_btn_delete_preset->GetParent()->Layout();

    if (m_type == Preset::TYPE_PRINTER)
        static_cast<TabPrinter*>(this)->m_initial_extruders_count = static_cast<TabPrinter*>(this)->m_extruders_count;

    // Parent preset is "default" after detaching, so we should to update UI values, related on parent preset
    if (detach)
        update_ui_items_related_on_parent_preset(m_presets->get_selected_preset_parent());

    update_changed_ui();

    /* If filament preset is saved for multi-material printer preset,
     * there are cases when filament comboboxs are updated for old (non-modified) colors,
     * but in full_config a filament_colors option aren't.*/
    if (m_type == Preset::TYPE_FILAMENT && wxGetApp().extruders_edited_cnt() > 1)
        wxGetApp().plater()->force_filament_colors_update();

    {
        // Profile compatiblity is updated first when the profile is saved.
        // Update profile selection combo boxes at the depending tabs to reflect modifications in profile compatibility.
        std::vector<Preset::Type> dependent;
        switch (m_type) {
        case Preset::TYPE_PRINT:
            dependent = { Preset::TYPE_FILAMENT };
            break;
        case Preset::TYPE_SLA_PRINT:
            dependent = { Preset::TYPE_SLA_MATERIAL };
            break;
        case Preset::TYPE_PRINTER:
            if (static_cast<const TabPrinter*>(this)->m_printer_technology == ptFFF)
                dependent = { Preset::TYPE_PRINT, Preset::TYPE_FILAMENT };
            else
                dependent = { Preset::TYPE_SLA_PRINT, Preset::TYPE_SLA_MATERIAL };
            break;
        default:
            break;
        }
        for (Preset::Type preset_type : dependent)
            wxGetApp().get_tab(preset_type)->update_tab_ui();
    }

    // show() reloads the presets, so only a visible Compare dialog needs updating.
    DiffPresetDialog* diff_dialog = DiffPresetDialog::if_built();
    if (diff_dialog != nullptr && diff_dialog->IsShown())
        diff_dialog->update_presets(m_type);

    return true;
}

Tab::DeleteBlock Tab::can_delete_preset(const PresetCollection& presets, const Preset& preset, std::vector<std::string>* inherited_by)
{
    std::vector<std::string> children;
    // Only a base preset is inherited from: the presets under it would no longer load.
    if (presets.get_preset_base(preset) == &preset)
        for (const Preset& other : presets)
            if (other.inherits() == preset.name)
                children.push_back(other.name);
    const bool inherited = !children.empty();
    if (inherited_by != nullptr)
        *inherited_by = std::move(children);
    // Preset::can_overwrite(), which shows the Delete button, is these two.
    if (preset.is_system || preset.is_default)
        return DeleteBlock::System;
    if (preset.is_from_bundle())
        return DeleteBlock::FromBundle;
    return inherited ? DeleteBlock::InheritedFrom : DeleteBlock::None;
}

// Called for a currently selected preset.
void Tab::delete_preset(Ops::Prompts prompts)
{
    const bool ask = prompts == Ops::Prompts::Ask;
    auto current_preset = m_presets->get_selected_preset();
    // Don't let the user delete the ' - default - ' configuration.
    //BBS: add project embedded preset logic and refine is_external
    wxString msg;
    bool     confirm_delete_third_party_printer = false;
    bool     is_base_preset                 = false;
    if (m_presets->get_preset_base(current_preset) == &current_preset) { //root preset
        is_base_preset = true;
        if (current_preset.type == Preset::Type::TYPE_PRINTER && !current_preset.is_system) { //Customize third-party printers
            Preset &current_preset = m_presets->get_selected_preset();
            // The same presets select_preset() deletes along with the printer.
            const int filament_preset_num = int(m_preset_bundle->filaments.get_user_presets_for_printer(current_preset.name).size());
            const int process_preset_num  = int(m_preset_bundle->prints.get_user_presets_for_printer(current_preset.name).size());

            // With nothing attached, the plain delete confirmation below is asked instead.
            if (ask && filament_preset_num + process_preset_num > 0) {
                DeleteConfirmDialog
                    dlg(parent(), wxString(SLIC3R_APP_FULL_NAME) + " - " + _L("Delete"),
                        // TRN %1% is "N filament preset(s)", %2% is "N process preset(s)".
                        format_wxstr(_L("%1% and %2% are attached to this printer. Those presets would be deleted if the printer is deleted."),
                                     wxString::Format(_L_PLURAL("%d filament preset", "%d filament presets", filament_preset_num), filament_preset_num),
                                     wxString::Format(_L_PLURAL("%d process preset", "%d process presets", process_preset_num), process_preset_num)));
                int res = dlg.ShowModal();
                if (res != wxID_OK) return;
                confirm_delete_third_party_printer = true;
            }
        }
        std::vector<std::string> inherited_by;
        can_delete_preset(*m_presets, current_preset, &inherited_by);
        const int count = int(inherited_by.size());
        wxString  presets;
        for (const std::string& name : inherited_by)
            presets += "\n - " + from_u8(name);
        if (count > 0) {
            msg = _L("Presets inherited by other presets cannot be deleted!");
            msg += "\n";
            msg += _L_PLURAL("The following preset inherits this preset.",
                            "The following presets inherit this preset.", count);
            wxString title = _L("Delete Preset");
            MessageDialog(parent(), msg + presets, title, wxOK | wxICON_ERROR).ShowModal();
            return;
        }
    }

    BOOST_LOG_TRIVIAL(info) << boost::format("delete preset %1%, setting_id %2%, user_id %3%, base_id %4%, sync_info %5%, type %6%")
        %current_preset.name%current_preset.setting_id%current_preset.user_id%current_preset.base_id%current_preset.sync_info
        %Preset::get_type_string(m_type);
    PhysicalPrinterCollection& physical_printers = m_preset_bundle->physical_printers;

    if (m_type == Preset::TYPE_PRINTER && !physical_printers.empty())
    {
        // Check preset for delete in physical printers
        // Ask a customer about next action, if there is a printer with just one preset and this preset is equal to delete
        std::vector<std::string> ph_printers        = physical_printers.get_printers_with_preset(current_preset.name);
        std::vector<std::string> ph_printers_only   = physical_printers.get_printers_with_only_preset(current_preset.name);

        //if (!ph_printers.empty()) {
        //    msg += _L_PLURAL("The physical printer below is based on the preset, you are going to delete.",
        //                        "The physical printers below are based on the preset, you are going to delete.", ph_printers.size());
        //    for (const std::string& printer : ph_printers)
        //        msg += "\n    \"" + from_u8(printer) + "\",";
        //    msg.RemoveLast();
        //    msg += "\n" + _L_PLURAL("Note, that the selected preset will be deleted from this printer too.",
        //                            "Note, that the selected preset will be deleted from these printers too.", ph_printers.size()) + "\n\n";
        //}

        //if (!ph_printers_only.empty()) {
        //    msg += _L_PLURAL("The physical printer below is based only on the preset, you are going to delete.",
        //                        "The physical printers below are based only on the preset, you are going to delete.", ph_printers_only.size());
        //    for (const std::string& printer : ph_printers_only)
        //        msg += "\n    \"" + from_u8(printer) + "\",";
        //    msg.RemoveLast();
        //    msg += "\n" + _L_PLURAL("Note, that this printer will be deleted after deleting the selected preset.",
        //                            "Note, that these printers will be deleted after deleting the selected preset.", ph_printers_only.size()) + "\n\n";
        //}
        if (!ph_printers.empty() || !ph_printers_only.empty()) {
            msg += _L_PLURAL("The following preset will be deleted too:", "The following presets will be deleted too:", ph_printers.size() + ph_printers_only.size());
            for (const std::string &printer : ph_printers) msg += "\n    \"" + from_u8(printer) + "\",";
            for (const std::string &printer : ph_printers_only) msg += "\n    \"" + from_u8(printer) + "\",";
            msg.RemoveLast();
            // msg += "\n" + _L_PLURAL("Note, that the selected preset will be deleted from this printer too.",
            //                        "Note, that the selected preset will be deleted from these printers too.", ph_printers.size()) + "\n\n";
        }
    }

    if (is_base_preset && (current_preset.type == Preset::Type::TYPE_FILAMENT)) {
        msg += from_u8(_u8L("Are you sure to delete the selected preset?\nIf the preset corresponds to a filament currently in use on your printer, please reset the filament information for that slot."));
    } else {
        msg += _L("Are you sure you want to delete the selected preset?");
    }

    wxString title = _L("Delete Preset");
    if (current_preset.is_default || !(confirm_delete_third_party_printer || !ask ||
        //wxID_YES != wxMessageDialog(parent(), msg, title, wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION).ShowModal())
        wxID_YES == MessageDialog(parent(), msg, title, wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION).ShowModal()))
        return;

    // if we just delete preset from the physical printer
    if (m_presets_choice->is_selected_physical_printer()) {
        PhysicalPrinter& printer = physical_printers.get_selected_printer();

        // just delete this preset from the current physical printer
        printer.delete_preset(m_presets->get_edited_preset().name);
        // select first from the possible presets for this printer
        physical_printers.select_printer(printer);

        this->select_preset(physical_printers.get_selected_printer_preset_name());
        return;
    }

    // delete selected preset from printers and printer, if it's needed
    if (m_type == Preset::TYPE_PRINTER && !physical_printers.empty())
        physical_printers.delete_preset_from_printers(current_preset.name);

    // Select will handle of the preset dependencies, of saving & closing the depending profiles, and
    // finally of deleting the preset.
    this->select_preset("", true);

    BOOST_LOG_TRIVIAL(info) << boost::format("delete preset finished");
}

void Tab::toggle_show_hide_incompatible()
{
    m_show_incompatible_presets = !m_show_incompatible_presets;
    if (m_presets_choice)
        m_presets_choice->set_show_incompatible_presets(m_show_incompatible_presets);
    update_show_hide_incompatible_button();
    update_tab_ui();
}

void Tab::update_show_hide_incompatible_button()
{
    //BBS: GUI refactor
    /*m_btn_hide_incompatible_presets->SetBitmap_(m_show_incompatible_presets ?
        m_bmp_show_incompatible_presets : m_bmp_hide_incompatible_presets);
    m_btn_hide_incompatible_presets->SetToolTip(m_show_incompatible_presets ?
        "Both compatible an incompatible presets are shown. Click to hide presets not compatible with the current printer." :
        "Only compatible presets are shown. Click to show both the presets compatible and not compatible with the current printer.");*/
}

void Tab::update_ui_from_settings()
{
    // Show the 'show / hide presets' button only for the print and filament tabs, and only if enabled
    // in application preferences.
    m_show_btn_incompatible_presets = true;
    bool show = m_show_btn_incompatible_presets && m_type != Slic3r::Preset::TYPE_PRINTER;
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();
    //show ? m_btn_hide_incompatible_presets->Show() :  m_btn_hide_incompatible_presets->Hide();
    // If the 'show / hide presets' button is hidden, hide the incompatible presets.
    if (show) {
        update_show_hide_incompatible_button();
    }
    else {
        if (m_show_incompatible_presets) {
            m_show_incompatible_presets = false;
            update_tab_ui();
        }
    }
}

void Tab::create_line_with_widget(ConfigOptionsGroup* optgroup, const std::string& opt_key, const std::string& path, widget_t widget)
{
    Line line = optgroup->create_single_option_line(opt_key);
    line.widget = widget;
    line.label_path = path;

    // set default undo ui
    line.set_undo_bitmap(&m_bmp_white_bullet);
    line.set_undo_to_sys_bitmap(&m_bmp_white_bullet);
    line.set_undo_tooltip(&m_tt_white_bullet);
    line.set_undo_to_sys_tooltip(&m_tt_white_bullet);
    line.set_label_colour(&m_default_text_clr);

    optgroup->append_line(line);
}

static void toggle_compatible_condition(Tab& tab, const std::string& key, bool enabled)
{
    tab.toggle_option(key, enabled, -1,
        _L("Select \"All\" to edit the compatibility condition instead of using an explicit profile list."));
}

// Return a callback to create a Tab widget to mark the preferences as compatible / incompatible to the current printer.
wxSizer* Tab::compatible_widget_create(wxWindow* parent, PresetDependencies &deps)
{
    deps.checkbox = new LabeledCheckBox(parent, _L("All"));
    wxGetApp().UpdateDarkUI(deps.checkbox, false, true);

    // ORCA modernize button style
    Button* btn = new Button(parent, _(L("Set")) + " " + dots);
    btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);
    deps.btn = btn;

    auto sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->Add((deps.checkbox), 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(new wxStaticText(parent, wxID_ANY, "  ")); // weirdly didnt apply AddSpacer or wxRIGHT border
    sizer->Add((deps.btn), 0, wxALIGN_CENTER_VERTICAL);

    deps.checkbox->Bind(wxEVT_CHECKBOX, ([this, &deps](wxCommandEvent& e) {
        bool state = e.IsChecked();
        deps.checkbox->SetValue(state);
        deps.btn->Enable(!state);
        // All printers have been made compatible with this preset.
        if (state)
            this->load_key_value(deps.key_list, std::vector<std::string> {});
        toggle_compatible_condition(*this, deps.key_condition, state);
        this->update_changed_ui();
        e.Skip();
    }), deps.checkbox->GetId());

    if (deps.checkbox){
        bool is_empty = m_config->option<ConfigOptionStrings>(deps.key_list)->values.empty();
        deps.checkbox->SetValue(is_empty);
        deps.btn->Enable(!is_empty);
    }

    /*
    if (m_compatible_printers.checkbox) {
        bool is_empty = m_config->option<ConfigOptionStrings>("compatible_printers")->values.empty();
        m_compatible_printers.checkbox->SetValue(is_empty);
        is_empty ? m_compatible_printers.btn->Disable() : m_compatible_printers.btn->Enable();
    }

    if (m_compatible_prints.checkbox) {
        bool is_empty = m_config->option<ConfigOptionStrings>("compatible_prints")->values.empty();
        m_compatible_prints.checkbox->SetValue(is_empty);
        is_empty ? m_compatible_prints.btn->Disable() : m_compatible_prints.btn->Enable();
    }
    */

    deps.btn->Bind(wxEVT_BUTTON, ([this, parent, &deps](wxCommandEvent& e)
    {
        // Collect names of non-default non-external profiles.
        PrinterTechnology printer_technology = m_preset_bundle->printers.get_edited_preset().printer_technology();
        PresetCollection &depending_presets  = (deps.type == Preset::TYPE_PRINTER) ? m_preset_bundle->printers :
                (printer_technology == ptFFF) ? m_preset_bundle->prints : m_preset_bundle->sla_prints;
        wxArrayString presets;
        for (size_t idx = 0; idx < depending_presets.size(); ++ idx)
        {
            Preset& preset = depending_presets.preset(idx);
            //BBS: add project embedded preset logic and refine is_external
            bool add = ! preset.is_default;
            //bool add = ! preset.is_default && ! preset.is_external;
            if (add && deps.type == Preset::TYPE_PRINTER)
                // Only add printers with the same technology as the active printer.
                add &= preset.printer_technology() == printer_technology;
            if (add)
                presets.Add(from_u8(preset.name));
        }

        if(deps.type == Preset::TYPE_PRINTER){
            deps.dialog_title = _L("Compatible printers");
            deps.dialog_label = _L("Select printers");
        }else{
            deps.dialog_title = _L("Compatible process profiles");
            deps.dialog_label = _L("Select profiles");
        }

        MultiChoiceDialog dlg(parent, deps.dialog_label, deps.dialog_title, presets);
        wxGetApp().UpdateDlgDarkUI(&dlg);
        // Collect and set indices of depending_presets marked as compatible.
        wxArrayInt selections;
        auto *compatible_printers = dynamic_cast<const ConfigOptionStrings*>(m_config->option(deps.key_list));
        if (compatible_printers != nullptr && !compatible_printers->values.empty())
            for (auto preset_name : compatible_printers->values)
                for (size_t idx = 0; idx < presets.GetCount(); ++idx)
                    if (presets[idx] == from_u8(preset_name)) {
                        selections.Add(idx);
                        break;
                    }
        dlg.SetSelections(selections);
        dlg.SetSize(FromDIP(wxSize(360, 480)));
        std::vector<std::string> value;
        // Show the dialog.
        if (dlg.ShowModal() == wxID_OK) {
            selections.Clear();
            selections = dlg.GetSelections();
            // leave list empty if all items checked. this will check "All" checkbox automatically. also fixes unnecessary config change
            if(selections.GetCount() != presets.GetCount())
                for (auto idx : selections)
                    value.push_back(presets[idx].ToUTF8().data());
            if (value.empty()) {
                deps.checkbox->SetValue(1);
                deps.btn->Disable();
            }
            // All depending_presets have been made compatible with this preset.
            this->load_key_value(deps.key_list, value);
            this->update_changed_ui();
        }
    }));

    return sizer;
}

void TabPrinter::set_extruder_volume_type(int extruder_id, NozzleVolumeType type)
{
    // -1 means single extruder, so we should default use extruder id 0
    if (extruder_id == -1)
        extruder_id = 0;
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    assert(nozzle_volumes->values.size() > (size_t)extruder_id);
    nozzle_volumes->values[extruder_id] = type;

    // Carry the extruder's nozzle count over to the new flow type and refresh the sidebar badge.
    onNozzleVolumeTypeSwitch(m_preset_bundle, extruder_id, type);
    updateNozzleCountDisplay(m_preset_bundle, extruder_id, type);

    on_value_change((boost::format("nozzle_volume_type#%1%") % extruder_id).str(), int(type));

    //save to app config
    if (!m_base_preset_name.empty()) {
        // do not save hybrid flow status to config: it depends on the nozzles currently installed
        // on the connected printer, so it must not be restored in a later session
        ConfigOptionEnumsGeneric nozzle_volume_type_option = *m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
        for (size_t i = 0; i < nozzle_volume_type_option.values.size(); i++) {
            if (nozzle_volume_type_option.values[i] == (int) nvtHybrid)
                nozzle_volume_type_option.values[i] = (int) nvtStandard;
        }
        std::string nozzle_volume_type_str = nozzle_volume_type_option.serialize();
        wxGetApp().app_config->save_nozzle_volume_types_to_config(m_base_preset_name, nozzle_volume_type_str);
    }

}

// Return a callback to create a TabPrinter widget to edit bed shape
wxSizer* TabPrinter::create_bed_shape_widget(wxWindow* parent)
{
    // ORCA modernize button style
    Button* btn = new Button(parent, _(L("Set")) + " " + dots);
    btn->SetStyle(ButtonStyle::Regular, ButtonType::Parameter);

    auto sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->Add(btn, 0, wxALIGN_CENTER_VERTICAL);

    btn->Bind(wxEVT_BUTTON, ([this](wxCommandEvent& e) {
            bool  is_configed_by_BBL = PresetUtils::system_printer_bed_model(m_preset_bundle->printers.get_edited_preset()).size() > 0;
            BedShapeDialog dlg(this);
            dlg.build_dialog(m_config->option<ConfigOptionPoints>("printable_area")->values,
                *m_config->option<ConfigOptionString>("bed_custom_texture"),
                *m_config->option<ConfigOptionString>("bed_custom_model"));
            if (dlg.ShowModal() == wxID_OK) {
                const std::vector<Vec2d>& shape = dlg.get_shape();
                const std::string& custom_texture = dlg.get_custom_texture();
                const std::string& custom_model = dlg.get_custom_model();
                if (!shape.empty())
                {
                    // Name the printer asset packs the bed files come from before the change
                    // propagates, so the manifest and the missing-plugin notices see them.
                    m_config->set_key_value("bed_custom_texture", new ConfigOptionString(custom_texture));
                    m_config->set_key_value("bed_custom_model", new ConfigOptionString(custom_model));
                    update_printer_asset_plugins(*m_config);
                    load_key_value("printable_area", shape);
                    load_key_value("bed_custom_texture", custom_texture);
                    load_key_value("bed_custom_model", custom_model);
                    update_changed_ui();
                }
            on_presets_changed();

            }
        }));

    {
        Search::SettingsIndex& index = wxGetApp().sidebar().settings_index();
        const Search::GroupAndCategory gc = index.get_group_and_category("printable_area", m_type);
        index.add_key("bed_custom_texture", m_type, gc.group, gc.category, gc.icon);
        index.add_key("bed_custom_model", m_type, gc.group, gc.category, gc.icon);
    }

    return sizer;
}

void TabPrinter::cache_extruder_cnt(const DynamicPrintConfig* config/* = nullptr*/)
{
    const DynamicPrintConfig& cached_config = config ? *config : m_presets->get_edited_preset().config;
    if (Preset::printer_technology(cached_config) == ptSLA)
        return;

    // get extruders count
    auto* nozzle_diameter = dynamic_cast<const ConfigOptionFloats*>(cached_config.option("nozzle_diameter"));
    m_cache_extruder_count = nozzle_diameter->values.size(); //m_extruders_count;
}

bool TabPrinter::apply_extruder_cnt_from_cache()
{
    if (m_presets->get_edited_preset().printer_technology() == ptSLA)
        return false;

    if (m_cache_extruder_count > 0) {
        m_presets->get_edited_preset().set_num_extruders(m_cache_extruder_count);
        m_cache_extruder_count = 0;
        return true;
    }
    return false;
}

void TabPrinter::refresh_printer_agent_dropdown() const
{
    auto* choice = dynamic_cast<PrinterAgentChoice*>(get_field("printer_agent"));
    if (!choice || !choice->getWindow())
        return;

    const auto agents = NetworkAgentFactory::get_registered_printer_agents();
    if (agents.empty())
        return;

    // why: rows live on PrinterAgentChoice now; rebuild them from the live registry and re-select the stored id.
    const std::string selected_agent = wxGetApp().preset_bundle->printers.get_edited_preset()
                                                 .config.opt_string("printer_agent");
    choice->reload_rows();
    choice->set_value(selected_agent, false);
    this->GetParent()->Layout();
}

bool Tab::validate_custom_gcodes()
{
    if (m_type != Preset::TYPE_FILAMENT &&
        (m_type != Preset::TYPE_PRINTER || static_cast<TabPrinter*>(this)->m_printer_technology != ptFFF))
        return true;
    if (m_active_page->title() != L("Custom G-code"))
        return true;

    // When we switch Settings tab after editing of the custom g-code, then warning message could ba already shown after KillFocus event
    // and then it's no need to show it again
    if (validate_custom_gcodes_was_shown) {
        validate_custom_gcodes_was_shown = false;
        return true;
    }

    bool valid = true;
    for (auto opt_group : m_active_page->m_optgroups) {
        assert(opt_group->opt_map().size() == 1);
        if (!opt_group->is_activated())
            break;
        std::string key = opt_group->opt_map().begin()->first;
        valid &= validate_custom_gcode(opt_group->title, boost::any_cast<std::string>(opt_group->get_value(key)));
        if (!valid)
            break;
    }
    return valid;
}

// ORCA: Session-only suppression keys for temperature-pair safety warnings.
static std::unordered_set<std::string> s_filament_temp_pair_warning_suppressed_for_session;

// ORCA: Validate that first-layer and other-layer temperature pairs are within safety limits, and warn the user if not.
bool Tab::validate_filament_temperature_pairs()
{
    if (m_type != Preset::TYPE_FILAMENT || m_presets == nullptr)
        return true;

    // Warn only for newly edited state, not for unchanged presets.
    if (!m_presets->current_is_dirty())
        return true;

    Preset& edited_preset = m_presets->get_edited_preset();
    DynamicPrintConfig& config = edited_preset.config;
    const std::string suppress_key = edited_preset.name;
    // User opted out for this preset during current app session.
    if (!suppress_key.empty() && s_filament_temp_pair_warning_suppressed_for_session.count(suppress_key) > 0)
        return true;

    struct TempPairRule
    {
        wxString    label;
        std::string first_layer_key;
        std::string other_layer_key;
        int         max_delta;
    };

    std::vector<TempPairRule> temp_pair_rules;
    temp_pair_rules.push_back({_L("Nozzle"), "nozzle_temperature_initial_layer", "nozzle_temperature", 30});

    // Derive bed labels/keys from curr_bed_type metadata (BedType order excludes btDefault).
    if (const ConfigOptionDef* bed_type_def = print_config_def.get("curr_bed_type");
        bed_type_def != nullptr) {
        for (int bt = static_cast<int>(btPC); bt < static_cast<int>(btCount); ++bt) {
            const BedType     bed_type  = static_cast<BedType>(bt);
            const size_t      label_idx = static_cast<size_t>(bt - static_cast<int>(btPC));
            const std::string first_key = get_bed_temp_1st_layer_key(bed_type);
            const std::string other_key = get_bed_temp_key(bed_type);
            if (first_key.empty() || other_key.empty())
                continue;

            wxString label = _(bed_type_def->enum_labels[label_idx]);
            temp_pair_rules.push_back({label, first_key, other_key, 15});
        }
    }

    wxString invalid_pairs;
    int      invalid_count = 0;

    for (const TempPairRule& rule : temp_pair_rules) {
        if (!config.has(rule.first_layer_key) || !config.has(rule.other_layer_key))
            continue;

        const ConfigOptionInts* first_opt = config.option<ConfigOptionInts>(rule.first_layer_key);
        const ConfigOptionInts* other_opt = config.option<ConfigOptionInts>(rule.other_layer_key);
        if (first_opt == nullptr || other_opt == nullptr || first_opt->values.empty() || other_opt->values.empty())
            continue;

        const int first_temp = first_opt->get_at(0);
        const int other_temp = other_opt->get_at(0);

        // Keep existing semantics: 0 means unsupported/off for these temperatures.
        if (first_temp <= 0 || other_temp <= 0)
            continue;

        const int delta = std::abs(first_temp - other_temp);
        if (delta <= rule.max_delta)
            continue;

        const wxString deg_c   = wxString::FromUTF8(u8"\u2103" /* °C */);
        const wxString bullet  = wxString::FromUTF8("•");
        invalid_pairs += wxString::Format(_L(" - %s:\n    %s first layer %d %s, other layers %d %s\n    %s max delta %d %s, current delta %d %s\n"),
                                          rule.label, bullet, first_temp, deg_c, other_temp, deg_c, bullet, rule.max_delta, deg_c, delta, deg_c);
        ++invalid_count;
    }

    if (invalid_count == 0)
        return true;

    wxString msg_text = _L("Some first-layer and other-layer temperature pairs exceed safety limits.\n");
    msg_text += _L("\nInvalid pairs:\n");
    msg_text += invalid_pairs;
    msg_text += _L("\nYou can go back to edit values, or continue if this is intentional.");
    msg_text += _L("\n\nContinue anyway?");

    RichMessageDialog dialog(parent(), msg_text, _L("Temperature Safety Check"), wxYES | wxNO | wxICON_WARNING);
    dialog.SetButtonLabel(wxID_YES, _L("Continue"), true);
    dialog.SetButtonLabel(wxID_NO, _L_CONTEXT("Back", "Navigation"));
    dialog.ShowCheckBox(_L("Don't warn again for this preset"));
    const int answer = dialog.ShowModal();
    // Session-only suppression (does not modify/save filament preset data).
    if (dialog.IsCheckBoxChecked() && !suppress_key.empty())
        s_filament_temp_pair_warning_suppressed_for_session.insert(suppress_key);

    return answer == wxID_YES;
}

void Tab::set_just_edit(bool just_edit)
{
    m_just_edit = just_edit;
    if (just_edit) {
        if (m_presets_choice) m_presets_choice->Disable();
        if (m_btn_delete_preset) m_btn_delete_preset->Disable();
    } else {
        if (m_presets_choice) m_presets_choice->Enable();
        if (m_btn_delete_preset) m_btn_delete_preset->Enable();
    }
}

/// <summary>
///     Call from:
///         1: on_value_change "nozzle_volume_type"
///         2: on_preset_loaded (extruder_id = -1)
/// </summary>
/// <param name="extruder_id"></param>

void Tab::update_extruder_variants(int extruder_id, bool reload)
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << extruder_id;
    if (m_extruder_switch) {
        auto    nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
        int extruder_nums = m_preset_bundle->get_printer_extruder_count();
        nozzle_volumes->values.resize(extruder_nums);

        // Orca: update `m_actual_nozzle_volumes` to current selected ones
        m_actual_nozzle_volumes.resize(extruder_nums, NozzleVolumeType::nvtStandard);
        for (int i = 0; i < extruder_nums; i++) m_actual_nozzle_volumes[i] = (NozzleVolumeType)nozzle_volumes->values[i];

        // Orca: when every extruder uses the same variant (e.g. a non-Bambu dual-nozzle printer), the
        // switch has no nozzle variants to select and nothing to sync. The printer tab still enables it
        // to choose the extruder its Extruder and Motion ability pages edit.
        m_extruder_switch_variants = extruder_nums >= 2 && m_preset_bundle->support_different_extruders();
        if (m_extruder_switch_variants || (m_type == Preset::TYPE_PRINTER && extruder_nums >= 2)) {
            auto options = generate_extruder_options();
            m_extruder_switch->SetOptions(options);
            int item_n = options.empty() ? 0 : options.size();
            if (m_type == Preset::TYPE_PRINTER){ // we are on printer settings dialog and larger padding can be used
                int h_pad  = item_n > 8 ? 6 : (item_n > 6 ? 9 : (item_n > 5 ? 12 : (item_n > 4 ? 18 : (item_n > 3 ? 24 : (item_n > 2 ? 36 : 48)))));
                m_extruder_switch->SetButtonPadding(wxSize(h_pad, 3));
            }
            else {
                int h_pad  = item_n > 6 ? 6 : (item_n > 4 ? 10 : (item_n > 2 ? 20 : 36));
                m_extruder_switch->SetButtonPadding(wxSize(h_pad, 3));
            }

            int selection_index;
            if (extruder_id >= 0) {
                NozzleVolumeType current_nozzle_type = get_actual_nozzle_volume_type(extruder_id);
                selection_index = calculate_selection_index_for_extruder(extruder_id, current_nozzle_type);
            } else {
                selection_index = m_extruder_switch->GetSelection();
                if (selection_index < 0) {
                    selection_index = 0;
                }
            }

            m_extruder_switch->SetSelection(selection_index);
            m_extruder_switch->Enable(true);
            m_extruder_sync->Enable(true);
        } else {
            m_extruder_switch->Enable(false);
            m_extruder_sync->Enable(false);
        }
    } else if (m_variant_combo) {
        if (extruder_id >= 0)
            return;

        const int selection = m_variant_combo->GetSelection();
        auto      options   = generate_extruder_options();
        m_variant_combo->SetOptions(options);
        int item_n = options.empty() ? 0 : options.size();
        int h_pad  = item_n > 6 ? 6 : (item_n > 4 ? 8 : (item_n > 2 ? 20 : 36));
        m_variant_combo->SetButtonPadding(wxSize(h_pad, 3));

        if (!options.empty())
            m_variant_combo->SetSelection(selection < 0 || selection >= (int) options.size() ? 0 : selection);

        m_variant_combo->Enable(options.size() > 1);
    }
    switch_excluder(extruder_id, reload);
    if (m_type == Preset::TYPE_PRINT) {
        update_pages_with_multi_variant();
    }
    update_extruder_switch_colors();
    apply_sidebar_variant_style();
    update_variant_sizer_visibility();
    if (is_prepare_sidebar()) Layout();
}

// The variant switch tags are the narrowest place a volume type is named, so they abbreviate it;
// the flow combo boxes and the Printer tab's parameter labels keep the full names.
static wxString short_nozzle_volume_name(const std::string &volume_name)
{
    // Hybrid has no entry on purpose: it is never a variant string, and the switch lists its two
    // sub-nozzle types as separate tags (see generate_extruder_options).
    if (volume_name == "Standard")
        // TRN Short tag for the Standard nozzle flow type.
        return _L_CONTEXT("SF", "Nozzle flow type");
    if (volume_name == "High Flow")
        // TRN Short tag for the High Flow nozzle flow type.
        return _L_CONTEXT("HF", "Nozzle flow type");
    if (volume_name == "TPU High Flow")
        // TRN Short tag for the TPU High Flow nozzle flow type.
        return _L_CONTEXT("TPU HF", "Nozzle flow type");
    if (volume_name == "E3D High Flow")
        // TRN Short tag for the E3D High Flow nozzle flow type.
        return _L_CONTEXT("E3D HF", "Nozzle flow type");
    if (volume_name == "Extra High Flow")
        // TRN Short tag for the Extra High Flow nozzle flow type.
        return _L_CONTEXT("XHF", "Nozzle flow type");
    return from_u8(volume_name);
}

// Orca: Bambu dual-nozzle printers name their toolheads (extruder 0 is the left, deputy one); others number their tools.
static bool has_toolhead_names(PresetBundle &bundle) { return bundle.get_printer_extruder_count() == 2 && bundle.is_bbl_vendor(); }

static wxString extruder_display_name(PresetBundle &bundle, int extruder, ToolHeadNameCase name_case, bool short_name = false)
{
    if (!has_toolhead_names(bundle))
        return wxString::Format("T%d", extruder + 1);
    const std::string pt = bundle.printers.get_edited_preset().get_printer_type(&bundle);
    return _L(DevPrinterConfigUtil::get_toolhead_display_name(pt, extruder == 0 ? DEPUTY_EXTRUDER_ID : MAIN_EXTRUDER_ID,
                                                              ToolHeadComponent::Nozzle, name_case, short_name));
}

std::vector<wxString> Tab::generate_extruder_options()
{
    std::vector<wxString> options;
    if (m_type == Preset::TYPE_FILAMENT) {
        auto variants = m_config->option<ConfigOptionStrings>("filament_extruder_variant");
        if (!variants)
            return options;

        for (auto &v : variants->values)
            options.push_back(filament_variant_label(v));
        return options;
    }

    auto nozzle_volumes     = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    auto nozzle_volumes_def = m_preset_bundle->project_config.def()->get("nozzle_volume_type");
    int  extruder_nums      = m_preset_bundle->get_printer_extruder_count();

    if (!nozzle_volumes || extruder_nums <= 0) {
        return options;
    }

    // Orca: the printer tab has one tag per extruder, named as its former "Extruder N" pages were.
    // parse_extruder_selection() counts a hybrid extruder as two tags; that still lines up because
    // only the last extruder can be hybrid. When the extruders have nozzle variants, the tag also names
    // the one its pages edit, which the sidebar's nozzle volume type selects.
    if (m_type == Preset::TYPE_PRINTER) {
        for (int i = 0; i < extruder_nums; ++i) {
            wxString name = translate_category(wxString::Format("Extruder %d", i + 1), m_type);
            const NozzleVolumeType volume_type = NozzleVolumeType(nozzle_volumes->values[i]);
            if (m_extruder_switch_variants && volume_type != NozzleVolumeType::nvtHybrid)
                // TRN Printer settings extruder tab: the extruder's name, e.g. "Extruder 2", and its nozzle flow tag, e.g. "HF".
                name = wxString::Format(_L("%s: %s"), name, short_nozzle_volume_name(get_nozzle_volume_type_string(volume_type)));
            options.push_back(name);
        }
        return options;
    }

    for (int i = 0; i < extruder_nums; ++i) {
        wxString extruder_name = extruder_display_name(*m_preset_bundle, i, ToolHeadNameCase::TitleCase, true);
        NozzleVolumeType volume_type = NozzleVolumeType(nozzle_volumes->values[i]);

        if (volume_type == NozzleVolumeType::nvtHybrid) {
            options.push_back(wxString::Format("%s %s", extruder_name, short_nozzle_volume_name(get_nozzle_volume_type_string(NozzleVolumeType::nvtStandard))));
            options.push_back(wxString::Format("%s %s", extruder_name, short_nozzle_volume_name(get_nozzle_volume_type_string(NozzleVolumeType::nvtHighFlow))));
        } else if (is_prepare_sidebar() && volume_type == NozzleVolumeType::nvtStandard) {
            options.push_back(extruder_name);
        } else {
            options.push_back(wxString::Format("%s %s", extruder_name,
                                               short_nozzle_volume_name(get_nozzle_volume_type_string(volume_type))));
        }
    }
    return options;
}

Page *TabPrinter::extruder_page() const
{
    for (const PageShp &page : m_pages)
        if (page->title() == "Extruder")
            return page.get();
    return nullptr;
}

int TabPrinter::extruder_page_data_index(const std::string &field_id) const
{
    if (Page *page = extruder_page())
        for (const auto &group : page->m_optgroups)
            if (auto it = group->opt_map().find(field_id); it != group->opt_map().end())
                return it->second.second;
    return -1;
}

int TabPrinter::extruder_variant_index(int extruder)
{
    const auto *extruders = m_config->option<ConfigOptionEnumsGeneric>("extruder_type");
    const int   index     = extruder < int(extruders->size()) ?
                                m_config->get_index_for_extruder(extruder + 1, "printer_extruder_id", ExtruderType(extruders->values[extruder]),
                                                                 get_actual_nozzle_volume_type(extruder), "printer_extruder_variant") :
                                -1;
    return index < 0 ? extruder : index;
}

void TabPrinter::update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options)
{
    drop_unchanged_added_entries(dirty_options, *m_config, &m_presets->get_selected_preset());
    drop_unchanged_added_entries(nonsys_options, *m_config, m_presets->get_selected_preset_parent());
}

void TabPrinter::sync_extruders_count()
{
    if (m_printer_technology != ptFFF)
        return;
    const auto *nozzle_diameter = m_config->option<ConfigOptionFloats>("nozzle_diameter");
    if (nozzle_diameter == nullptr || nozzle_diameter->size() == m_extruders_count)
        return;
    extruders_count_changed(nozzle_diameter->size());
    init_options_list();
    update_all_extruder_variants();
}

void TabPrinter::activate_option(const std::string &opt_key, const wxString &category)
{
    wxString number;
    long     n = 0;
    const bool numbered = category.StartsWith("Extruder ", &number) && number.ToLong(&n);
    if (extruder_page() == nullptr || (!numbered && category != "Extruder")) {
        Tab::activate_option(opt_key, category);
        return;
    }

    // Selecting fires the switch's event, which re-targets the page (switch_excluder()).
    const int extruder_idx = (n >= 1 && n <= long(m_extruders_count)) ? int(n - 1) : 0;
    if (m_extruder_switch && m_extruder_switch->IsThisEnabled() && extruder_idx != get_current_active_extruder())
        m_extruder_switch->SetSelection(calculate_selection_index_for_extruder(extruder_idx, get_actual_nozzle_volume_type(extruder_idx)));

    // The page's controls are created for index 0.
    const auto pos = opt_key.find('#');
    Tab::activate_option(pos == std::string::npos ? opt_key : opt_key.substr(0, pos) + "#0", "Extruder");
}

NozzleVolumeType Tab::get_actual_nozzle_volume_type(int extruder_id)
{
    int extruder_count = m_preset_bundle->get_printer_extruder_count();
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    if (extruder_count == 1) {
        if (extruder_id < 0)
            return NozzleVolumeType::nvtStandard;

        return NozzleVolumeType(nozzle_volumes->values[extruder_id]);
    }

    if (extruder_id < 0 || extruder_id >= extruder_count)
        return NozzleVolumeType::nvtStandard;

    if (m_actual_nozzle_volumes.size() != static_cast<size_t>(extruder_count))
        m_actual_nozzle_volumes.resize(extruder_count, NozzleVolumeType::nvtStandard);

    return m_actual_nozzle_volumes[extruder_id];
}

std::vector<int> Tab::get_extruder_sync_targets(int extruder_id)
{
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    auto extruders      = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnumsGeneric>("extruder_type");
    const int count     = int(std::min(nozzle_volumes->size(), extruders->size()));
    std::vector<int> targets;
    if (extruder_id < 0 || extruder_id >= count)
        return targets;
    // A target needs the same drive and a nozzle that has the active nozzle's volume type.
    const NozzleVolumeType nozzle = get_actual_nozzle_volume_type(extruder_id);
    for (int i = 0; i < count; ++i) {
        const auto volume = NozzleVolumeType(nozzle_volumes->values[i]);
        if (i != extruder_id && extruders->values[i] == extruders->values[extruder_id] &&
            (volume == nozzle || volume == NozzleVolumeType::nvtHybrid))
            targets.push_back(i);
    }
    return targets;
}

bool Tab::extruder_sync_enabled()
{
    // Orca: a filament copies between its nozzle variants, and the printer's Extruder page between any extruders.
    if (m_variant_combo)
        return m_variant_combo->IsThisEnabled();
    if (is_printer_extruder_page(m_active_page))
        return m_preset_bundle->get_printer_extruder_count() >= 2;
    return m_extruder_switch_variants && !get_extruder_sync_targets(get_current_active_extruder()).empty();
}

bool Tab::variant_switch_active() const
{
    if (m_extruder_switch)
        return m_extruder_switch->IsThisEnabled();
    return m_variant_combo && m_variant_combo->IsThisEnabled();
}

void Tab::update_variant_sizer_visibility()
{
    if (!m_variant_sizer)
        return;
    const bool show = variant_switch_active() && m_active_page && !m_active_page->m_opt_id_map.empty();
    m_main_sizer->Show(m_variant_sizer, show);
    if (m_extruder_sync) {
        m_extruder_sync->Show(show);
        m_extruder_sync->Enable(extruder_sync_enabled());
    }
    GetParent()->Layout();
}

void Tab::switch_excluder(int extruder_id, bool reload)
{
    Preset & printer_preset = m_preset_bundle->printers.get_edited_preset();
    auto nozzle_volumes = m_preset_bundle->project_config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type");
    auto extruders      = printer_preset.config.option<ConfigOptionEnumsGeneric>("extruder_type");
    // An imported or incomplete printer can lack a tool roster. There is no
    // variant column to edit until the user chooses a complete printer setup.
    if (!nozzle_volumes || !extruders || nozzle_volumes->values.empty() || extruders->values.empty()) {
        if (m_extruder_switch) m_extruder_switch->Enable(false);
        if (m_variant_combo) m_variant_combo->Enable(false);
        return;
    }

    // Orca: the printer tab re-targets its pages to the extruder selected on the switch. Resolved before
    // the range check below, which keeps the extruder_type read in get_index_for_extruder in range.
    if (m_type == Preset::TYPE_PRINTER && extruder_id == -1)
        extruder_id = get_current_active_extruder();
    if (!m_variant_combo && (extruder_id >= (int)nozzle_volumes->size() || extruder_id >= (int)extruders->size()))
        extruder_id = 0;
    if (m_extruder_sync)
        m_extruder_sync->Enable(extruder_sync_enabled());
    if (m_extruder_switch) {
        int current_extruder = get_current_active_extruder();
        m_extruder_sync->Show();
        if (m_type != Preset::TYPE_PRINTER) {
            if (extruder_id == -1)
                extruder_id = current_extruder;
            else if (extruder_id != current_extruder)
                return;
        }
    } else if (m_variant_combo) {
        int current_variant = m_variant_combo->GetSelection();
        if (current_variant < 0)
            current_variant = 0;
        if (extruder_id == -1)
            extruder_id = current_variant;
        else if (extruder_id != current_variant)
            return;
    }
    auto get_index_for_extruder =
            [this, &extruders, variant_keys = extruder_variant_keys[m_type >= Preset::TYPE_COUNT ? Preset::TYPE_PRINT : m_type]](int extruder_id, int stride = 1) {
        const ExtruderType     extruder_type = ExtruderType(extruders->values[extruder_id]);
        const NozzleVolumeType volume_type   = get_actual_nozzle_volume_type(extruder_id);
        const int index = m_config->get_index_for_extruder(extruder_id + 1, variant_keys.first, extruder_type, volume_type,
                                                           variant_keys.second, stride);
        if (index >= 0)
            return index;
        // A config without this extruder's variant (a Bowden printer with a "Direct Drive Standard" process) still
        // gets its pages mapped: use the extruder's first variant, as slicing does.
        const std::string variant  = get_extruder_variant_string(extruder_type, volume_type);
        const auto       *variants = m_config->option<ConfigOptionStrings>(variant_keys.second);
        const auto       *ids      = variant_keys.first.empty() ? nullptr : m_config->option<ConfigOptionInts>(variant_keys.first);
        const int fallback = std::max(find_variant_index(variant, extruder_id + 1, variants ? variants->values : std::vector<std::string>(),
                                                         ids ? ids->values : std::vector<int>()),
                                      0);
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": no " << variant << " variant in " << variant_keys.second << ", using variant "
                                   << fallback;
        return fallback * stride;
    };
    auto index = m_variant_combo ? extruder_id : get_index_for_extruder(extruder_id == -1 ? 0 : extruder_id);
    if (index < 0)
        return;
    m_last_resolved_column = index;
    if (m_extruder_switch) m_extruder_switch->SetClientData(reinterpret_cast<void*>(static_cast<std::uintptr_t>(index)));
    if (m_variant_combo) m_variant_combo->SetClientData(reinterpret_cast<void *>(static_cast<std::uintptr_t>(index)));
    for (auto page : m_pages) {
        bool is_extruder = false;
        int  page_index  = index;
        if (m_type == Preset::TYPE_PRINTER) {
            if (page->title() == "Extruder")
                is_extruder = true;
            else if (page->title().StartsWith("Motion ability"))
                page_index = get_index_for_extruder(extruder_id == -1 ? 0 : extruder_id, 2);
        }
        page->m_opt_id_map.clear();
        for (auto group : page->m_optgroups) {
            for (auto &opt : group->opt_map()) {
                if (is_extruder && opt.second.second >= 0) {
                    // Per-variant options use the variant column, the others (nozzle_diameter,
                    // extruder_offset, ...) are sized by the extruder count and use the extruder.
                    const int idx = printer_options_with_variant_1.count(opt.second.first) > 0 ? page_index : extruder_id;
                    const_cast<int &>(opt.second.second) = idx;
                    page->m_opt_id_map.insert({opt.second.first + "#" + std::to_string(idx), opt.first});
                    group->draw_multi_extruder = variant_switch_active();
                    continue;
                }
                auto iter = std::find(printer_extruder_options.begin(), printer_extruder_options.end(), opt.second.first);
                if (iter != printer_extruder_options.end()) {
                    page->m_opt_id_map.insert({opt.first, opt.first});
                    continue;
                }

                if (opt.second.second >= 0) {
                    const_cast<int &>(opt.second.second) = page_index;
                    page->m_opt_id_map.insert({opt.second.first + "#" + std::to_string(page_index), opt.first});
                    group->draw_multi_extruder = variant_switch_active();
                }
            }
        }
    }
    if (reload) {
        reload_config();
        update_changed_ui();
        toggle_options();
        if (m_active_page)
            m_active_page->update_visibility(m_mode, true);
        m_page_view->GetParent()->Layout();
    }
}

void Tab::sync_excluder()
{
    // Orca: copies the modified values of the switch's selection to the extruders that can take them, or, on the
    // filament tab, to the filament's other nozzle variants. Each option keeps its values at its own position in every
    // column: the variant column of the active nozzle, the extruder for per-extruder options of the printer's Extruder
    // page, the variant for a filament.
    const bool extruder_page = is_printer_extruder_page(m_active_page);
    // Motion ability options hold a (normal, silent) pair per variant, so switch_excluder indexes that page with stride 2.
    const int          stride    = m_active_page->title().StartsWith("Motion ability") ? 2 : 1;
    const Preset::Type base_type = m_type >= Preset::TYPE_COUNT ? Preset::TYPE_PRINT : m_type;
    const auto        *extruders = m_preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnumsGeneric>("extruder_type");
    const int          source    = m_variant_combo ? std::max(0, m_variant_combo->GetSelection()) : get_current_active_extruder();
    const NozzleVolumeType active_nozzle = m_variant_combo ? NozzleVolumeType::nvtStandard : get_actual_nozzle_volume_type(source);
    const std::vector<int> targets       = m_variant_combo ? std::vector<int>() : get_extruder_sync_targets(source);
    auto position = [&](const std::string &key, int column) -> int {
        if (m_variant_combo)
            return filament_options_with_variant.count(key) > 0 ? column : -1;
        if (extruder_page && printer_options_with_variant_1.count(key) == 0)
            return column;
        // A per-variant option goes only to an extruder with the same drive and the active nozzle's variant.
        if (column != source && std::find(targets.begin(), targets.end(), column) == targets.end())
            return -1;
        const auto variant_keys = extruder_variant_keys[base_type];
        return m_config->get_index_for_extruder(column + 1, variant_keys.first, ExtruderType(extruders->values[column]), active_nozzle,
                                                variant_keys.second, stride);
    };

    // Extruders, or a filament's nozzle variants, in order.
    std::vector<int> columns;
    if (m_variant_combo) {
        const auto *variants = m_config->option<ConfigOptionStrings>("filament_extruder_variant");
        for (int variant = 0; variants != nullptr && variant < int(variants->size()); ++variant)
            columns.push_back(variant);
    } else if (extruder_page) {
        for (int extruder = 0; extruder < m_preset_bundle->get_printer_extruder_count(); ++extruder)
            columns.push_back(extruder);
    } else {
        if (position("", source) < 0)
            return;
        columns.push_back(source);
        for (int extruder : targets)
            if (position("", extruder) >= 0)
                columns.push_back(extruder);
        std::sort(columns.begin(), columns.end());
    }
    if (columns.size() < 2)
        return;

    UnsavedChangesDialog::SyncExtruderParams params{nullptr, {}, 0, {}};
    auto dirty_options = m_presets->current_dirty_options(true);
    DynamicConfig config_origin;
    for (int i = 0; i < dirty_options.size(); ++i) {
        auto &opt = dirty_options[i];
        auto n= opt.find('#');
        if (n == std::string::npos)
            continue;
        const std::string key  = opt.substr(0, n);
        const int         from = position(key, source);
        auto field = from < 0 ? nullptr : m_active_page->get_field(key, from + 256);
        auto line  = from < 0 ? nullptr : m_active_page->get_line(key, from + 256);
        ++n;
        auto is_from_slot = [&](const std::string &dirty_opt) {
            int slot = std::atoi(dirty_opt.c_str() + n);
            return slot >= from && slot < from + stride;
        };
        bool dirty = is_from_slot(opt);
        while (i + 1 < dirty_options.size() && dirty_options[i + 1].compare(0, n, opt, 0, n) == 0) {
            dirty |= is_from_slot(dirty_options[i + 1]);
            ++i;
        }
        if (field == nullptr || line == nullptr || !dirty)
            continue;
        UnsavedChangesDialog::SyncExtruderParams::Positions positions{stride, {}};
        size_t width = 0; // values the option needs to hold one for every column
        for (int column : columns) {
            positions.index.push_back(position(key, column));
            if (positions.index.back() >= 0)
                width = std::max(width, size_t(positions.index.back() + stride));
        }
        std::unique_ptr<ConfigOptionVectorBase> origin(dynamic_cast<ConfigOptionVectorBase*>(m_config->option(key)->clone()));
        // A vector shorter than the columns gives the missing ones its first value; pad it with that, so the
        // dialog can read every column.
        if (origin->size() < width)
            origin->set_at(origin.get(), width - 1, width - 1);
        const std::vector<std::string> values = origin->vserialize();
        bool changes = false;
        for (int index : positions.index)
            for (int s = 0; index >= 0 && s < stride; ++s)
                changes |= values[index + s] != values[from + s];
        if (changes) {
            config_origin.set_key_value(key, origin.release());
            params.positions.emplace(key, std::move(positions));
        }
    }
    if (config_origin.empty()) {
        MessageDialog md(wxGetApp().plater(), _L("No modifications need to be copied."), _L("Copy parameters"), wxICON_INFORMATION | wxOK);
        md.ShowModal();
        return;
    }

    // Orca: the columns are named by this tab's switch tags.
    const std::vector<wxString> tags = generate_extruder_options();
    auto tag_name = [&](int column) {
        const size_t tag = m_variant_combo ? size_t(column) : size_t(calculate_selection_index_for_extruder(column, active_nozzle));
        return tag < tags.size() ? tags[tag] : wxString::Format("T%d", column + 1);
    };
    // A Bambu dual-nozzle printer's message names its nozzles within a sentence; the others use the tags.
    const bool toolheads    = !m_variant_combo && has_toolhead_names(*m_preset_bundle);
    auto       message_name = [&](int column) {
        return toolheads ? extruder_display_name(*m_preset_bundle, column, ToolHeadNameCase::LowerCase) : tag_name(column);
    };
    params.config = &config_origin;
    wxString to_names;
    for (int column : columns) {
        if (column == source)
            params.source = int(params.titles.size());
        else
            to_names += (to_names.empty() ? "" : ", ") + message_name(column);
        params.titles.push_back(tag_name(column));
    }
    const wxString from_name = message_name(source);
    wxString title = wxString::Format(_L("Modify parameters of %s"), to_names);
    wxString header;
    if (toolheads)
        header = wxString::Format(_L("Do you want to modify the following parameters of the %s to that of the %s?"), to_names, from_name);
    else
        // TRN %1% is the extruder (or nozzle variant) the values are copied from, %2% the list of those they are copied to, as the switch names them, e.g. "T2 HF, T3 HF".
        header = format_wxstr(_L("Do you want to copy the following parameters of %1% to %2%?"), from_name, to_names);
    UnsavedChangesDialog dlg(title, header, base_type, params);
    dlg.ShowModal();
    DynamicConfig config_to_apply;
    // The ticked copies, as a publish host receives them: the element the source column holds and
    // the element each target column takes.
    std::vector<PublishCopiedValue> copied;
    if (dlg.transfer_changes())
        for (const auto &[key, index] : dlg.get_sync_selection()) {
            const auto &positions = params.positions.at(key);
            const int   from      = positions.index[params.source];
            if (!config_to_apply.has(key))
                config_to_apply.set_key_value(key, m_config->option(key)->clone());
            for (int s = 0; s < positions.stride; ++s)
                dynamic_cast<ConfigOptionVectorBase *>(config_to_apply.option(key))->set_at(m_config->option(key), index + s, from + s);
            copied.push_back({key, index, positions.stride});
        }
    if (!config_to_apply.empty()) {
        m_config->apply(config_to_apply);
        auto &applying_keys = const_cast<t_config_option_keys&>(m_config_manipulation.applying_keys());
        if (m_type > Preset::TYPE_COUNT)
            applying_keys = config_to_apply.keys();
        reload_config();
        if (m_type > Preset::TYPE_COUNT)
            applying_keys.clear();
        update_changed_ui();
        update();
        if (m_active_page)
            m_active_page->update_visibility(m_mode, true);
        m_page_view->GetParent()->Layout();
        if (m_publish_host) {
            // The host's filter, gating and marks follow the copy, which is an edit to every row it
            // lands in, and then the copies go to the real presets: only the host knows which of
            // them a row publishes and where the preset behind it lives.
            notify_rules_applied();
            if (m_on_publish_copy)
                m_on_publish_copy(copied);
        }
    }
}

void Tab::compatible_widget_reload(PresetDependencies &deps)
{
    Field* field = this->get_field(deps.key_condition);
    // A publish tab builds no compatibility bar, so its widget may be absent.
    if (!field || deps.btn == nullptr || deps.checkbox == nullptr)
        return;

    bool has_any = ! m_config->option<ConfigOptionStrings>(deps.key_list)->values.empty();
    has_any ? deps.btn->Enable() : deps.btn->Disable();
    deps.checkbox->SetValue(! has_any);

    toggle_compatible_condition(*this, deps.key_condition, !has_any);
}

void Tab::set_tooltips_text()
{
    // --- Tooltip text for reset buttons (for whole options group)
    // Text to be shown on the "Revert to system" aka "Lock to system" button next to each input field.
    //m_ttg_value_lock =		_(L("LOCKED LOCK icon indicates that the settings are the same as the system (or default) values "
    //                            "for the current option group"));
    //m_ttg_value_unlock =	_(L("UNLOCKED LOCK icon indicates that some settings were changed and are not equal "
    //                            "to the system (or default) values for the current option group.\n"
    //                            "Click to reset all settings for current option group to the system (or default) values."));
    //m_ttg_white_bullet_ns =	_(L("WHITE BULLET icon indicates a non system (or non default) preset."));
    //m_ttg_non_system =		&m_ttg_white_bullet_ns;
    // Text to be shown on the "Undo user changes" button next to each input field.
    //m_ttg_white_bullet =	_(L("WHITE BULLET icon indicates that the settings are the same as in the last saved "
    //                            "preset for the current option group."));
    //m_ttg_value_revert =	_(L("BACK ARROW icon indicates that the settings were changed and are not equal to "
    //                            "the last saved preset for the current option group.\n"
    //                            "Click to reset all settings for the current option group to the last saved preset."));

    // --- Tooltip text for reset buttons (for each option in group)
    // Text to be shown on the "Revert to system" aka "Lock to system" button next to each input field.
    //m_tt_value_lock =		_(L("LOCKED LOCK icon indicates that the value is the same as the system (or default) value."));
    m_tt_value_unlock =		_(L("Click to reset current value and attach to the global value."));
    // 	m_tt_white_bullet_ns=	_(L("WHITE BULLET icon indicates a non system preset."));
    //m_tt_non_system =		&m_ttg_white_bullet_ns;
    // Text to be shown on the "Undo user changes" button next to each input field.
    //m_tt_white_bullet =		_(L("WHITE BULLET icon indicates that the value is the same as in the last saved preset."));
    m_tt_value_revert =		_(L("Click to drop current modifications and reset to saved value."));
}

//BBS: GUI refactor
Page::Page(wxWindow* parent, const wxString& title, int iconID, wxPanel* tab_owner) :
        m_tab_owner(tab_owner),
        m_parent(parent),
        m_title(title),
        m_iconID(iconID)
{
    m_vsizer = (wxBoxSizer*)parent->GetSizer();
    m_page_title = NULL;
    m_item_color = &wxGetApp().get_label_clr_default();
}

void Page::reload_config()
{
    for (auto group : m_optgroups)
        group->reload_config();
}

void Page::update_visibility(ConfigOptionMode mode, bool update_contolls_visibility)
{
    bool ret_val = false;
#if HIDE_FIRST_SPLIT_LINE
    // BBS: no line spliter for first group
    bool first = true;
#endif
    for (auto group : m_optgroups) {
        ret_val = (update_contolls_visibility     ?
                   group->update_visibility(mode) :  // update visibility for all controlls in group
                   group->is_visible(mode)           // just detect visibility for the group
                   ) || ret_val;
#if HIDE_FIRST_SPLIT_LINE
        // BBS: no line spliter for first group
        if (update_contolls_visibility && ret_val && first) {
            if (group->stb) group->stb->Hide();
            first = false;
        }
#endif
    }

    m_show = ret_val;
    if (update_contolls_visibility)
        m_visibility_applied = true;
#ifdef __WXMSW__
    if (!m_show) return;
    // BBS: fix field control position
    wxTheApp->CallAfter([wp=std::weak_ptr<Page>(shared_from_this())]() {
        auto page = wp.lock();
        if (!page)
            return;

        for (auto group : page->m_optgroups) {
            if (group->custom_ctrl) group->custom_ctrl->fixup_items_positions();
        }
    });
#endif
}

void Page::activate(ConfigOptionMode mode, std::function<void()> throw_if_canceled)
{
#if 0 // BBS: page title
    if (m_page_title == NULL) {
        m_page_title = new Label(Label::Head_18, _(m_title), m_parent);
        m_vsizer->AddSpacer(30);
        m_vsizer->Add(m_page_title, 0, wxALIGN_CENTER);
        m_vsizer->AddSpacer(20);
    }
#else
    //m_vsizer->AddSpacer(10);
#endif
    for (size_t i = 0; i < m_optgroups.size(); ++i) {
        activate_group(i, mode, throw_if_canceled);
        throw_if_canceled();
    }

#ifdef __WXMSW__
    // BBS: fix field control position
    wxTheApp->CallAfter([wp = std::weak_ptr<Page>(shared_from_this())]() {
        auto page = wp.lock();
        if (!page)
            return;

        for (auto group : page->m_optgroups) {
            if (group->custom_ctrl)
                group->custom_ctrl->fixup_items_positions();
        }
    });
#endif
}

// Builds one option group; false when it already has its controls.
bool Page::activate_group(size_t i, ConfigOptionMode mode, std::function<void()> throw_if_canceled)
{
    auto& group = m_optgroups[i];
    if (!group->activate(throw_if_canceled))
        return false;
    if (group->custom_ctrl)
        group->custom_ctrl->set_option_state_registry(&static_cast<Tab*>(m_tab_owner)->option_state_registry());
    m_visibility_applied = false;
    m_vsizer->Add(group->sizer, 0, wxEXPAND | (group->is_legend_line() ? (wxLEFT|wxTOP) : wxALL),
        m_parent->FromDIP(group->compact_sidebar() ? 12 : 5));
    group->update_visibility(mode);
#if HIDE_FIRST_SPLIT_LINE
    // BBS: no line spliter for first group
    if (i == 0) group->stb->Hide();
#endif
    group->reload_config();
    return true;
}

// The first group without controls.
size_t Page::next_group_to_build() const
{
    return std::find_if(m_optgroups.begin(), m_optgroups.end(), [](const auto& group) { return !group->is_activated(); }) - m_optgroups.begin();
}

bool Page::build_pending() const
{
    return next_group_to_build() < m_optgroups.size();
}

bool Page::build_step(ConfigOptionMode mode)
{
    const size_t i = next_group_to_build();
    if (i < m_optgroups.size())
        activate_group(i, mode, [] {});
    return build_pending();
}

void Page::clear()
{
    for (auto group : m_optgroups)
        group->clear();
    m_page_title = NULL;
    m_visibility_applied = false;
}

void Page::msw_rescale()
{
    for (auto group : m_optgroups) {
        group->msw_rescale();
        if (group->sizer && group->compact_sidebar()) {
            if (auto* item = m_vsizer->GetItem(group->sizer))
                item->SetBorder(m_parent->FromDIP(12));
        }
    }
}

void Page::sys_color_changed()
{
    for (auto group : m_optgroups)
        group->sys_color_changed();
}

void Page::refresh()
{
    for (auto group : m_optgroups)
        group->refresh();
}

Field *Page::get_field(const t_config_option_key &opt_key, int opt_index /*= -1*/) const
{
    Field *field = nullptr;
    auto   opt_key2 = opt_key;
    if (opt_index >= 256) {
        auto iter = m_opt_id_map.find(opt_key + '#' + std::to_string(opt_index - 256));
        if (iter != m_opt_id_map.end())
            opt_key2 = iter->second;
    }
    for (auto opt : m_optgroups) {
        field = opt->get_fieldc(opt_key2, opt_index);
        if (field != nullptr) return field;
    }
    return field;
}

Line *Page::get_line(const t_config_option_key &opt_key, int opt_index)
{
    Line *line = nullptr;
    auto   opt_key2 = opt_key;
    if (opt_index >= 256) {
        auto iter = m_opt_id_map.find(opt_key + '#' + std::to_string(opt_index - 256));
        if (iter != m_opt_id_map.end())
            opt_key2 = iter->second;
    } else if (opt_index >= 0) {
        assert(opt_key.find('#') == std::string::npos);
        opt_key2 = opt_key + '#' + std::to_string(opt_index);
    }
    for (auto opt : m_optgroups) {
        line = opt->get_line(opt_key2);
        if (line != nullptr) return line;
    }
    return line;
}

bool Page::set_value(const t_config_option_key &opt_key, const boost::any &value)
{
    bool changed = false;
    for(auto optgroup: m_optgroups) {
        if (optgroup->set_value(opt_key, value))
            changed = true ;
    }
    return changed;
}

// package Slic3r::GUI::Tab::Page;
ConfigOptionsGroupShp Page::new_optgroup(const wxString &title, const wxString &icon, int noncommon_label_width /*= -1*/, bool is_extruder_og /* false */)
{
    //! config_ have to be "right"
    ConfigOptionsGroupShp optgroup  = is_extruder_og ? std::make_shared<ExtruderOptionsGroup>(m_parent, title, icon, m_config, true) // ORCA: add support for icons
        : std::make_shared<ConfigOptionsGroup>(m_parent, title, icon, m_config, true);
    optgroup->split_multi_line     = this->m_split_multi_line;
    optgroup->option_label_at_right = this->m_option_label_at_right;
    if (noncommon_label_width >= 0)
        optgroup->label_width = noncommon_label_width;

//BBS: GUI refactor
/*#ifdef __WXOSX__
    auto tab = parent()->GetParent()->GetParent();// GetParent()->GetParent();
#else
    auto tab = parent()->GetParent();// GetParent();
#endif*/
    auto tab = m_tab_owner;
    Tab *owner = static_cast<Tab*>(tab);
    optgroup->set_compact_sidebar(owner->is_prepare_sidebar());
    // A publish group never registers in the Speed Dial.
    if (owner->is_publish_host())
        optgroup->index_in_search = false;
    optgroup->set_config_category_and_type(m_title, owner->type());
    optgroup->m_on_change = [tab](t_config_option_key opt_key, boost::any value) {
        //! This function will be called from OptionGroup.
        //! Using of CallAfter is redundant.
        //! And in some cases it causes update() function to be recalled again
//!        wxTheApp->CallAfter([this, opt_key, value]() {
            static_cast<Tab*>(tab)->update_dirty();
            static_cast<Tab*>(tab)->on_value_change(opt_key, value);
//!        });
    };

    optgroup->m_revert_to_source = [tab](const std::string& key) {
        auto* owner = static_cast<Tab*>(tab);
        auto* plater = wxGetApp().plater();
        if (owner->is_ui_update_postponed() || !owner->is_prepare_sidebar() || owner->type() != Preset::TYPE_PRINT || !plater ||
            !plater->get_partplate_list().independent_setups() ||
            std::find(plate_process_edit_keys().begin(), plate_process_edit_keys().end(), key) == plate_process_edit_keys().end()) return false;
        const auto generation = wxGetApp().sidebar().settings_edit_generation();
        owner->CallAfter([key, generation] {
            if (wxGetApp().is_closing() || generation != wxGetApp().sidebar().settings_edit_generation()) return;
            wxGetApp().sidebar().apply_scope_setting(key, nullptr, true);
            wxGetApp().sidebar().update_settings_scope(true);
        });
        return true;
    };
    optgroup->m_get_initial_config = [tab]() {
        auto* owner = static_cast<Tab*>(tab);
        DynamicPrintConfig config = owner->m_presets->get_selected_preset().config;
        // A process field on an independent plate resets to its inherited value.
        // Printer/material fields and the reusable preset editor retain Orca's reset behavior.
        config.apply(owner->inherited_process_values());
        return config;
    };

    optgroup->m_get_sys_config = [tab]() {
        // A default preset is its own parent, so a publish tab's seeded preset always resolves one;
        // the fallback only guards a collection whose selection has no parent at all.
        Tab *owner = static_cast<Tab*>(tab);
        const Preset *parent = owner->m_presets->get_selected_preset_parent();
        return parent != nullptr ? parent->config : owner->m_presets->get_selected_preset().config;
    };

    optgroup->have_sys_config = [tab]() {
        return static_cast<Tab*>(tab)->m_presets->get_selected_preset_parent() != nullptr;
    };

    optgroup->rescale_extra_column_item = [](wxWindow* win) {
        auto *ctrl = dynamic_cast<wxStaticBitmap*>(win);
        if (ctrl == nullptr)
            return;

        ctrl->SetBitmap(reinterpret_cast<ScalableBitmap*>(ctrl->GetClientData())->bmp());
    };

    m_optgroups.push_back(optgroup);

    return optgroup;
}

const ConfigOptionsGroupShp Page::get_optgroup(const wxString& title) const
{
    for (ConfigOptionsGroupShp optgroup : m_optgroups) {
        if (optgroup->title == title)
            return optgroup;
    }

    return nullptr;
}

void TabSLAMaterial::build()
{
    m_presets = &m_preset_bundle->sla_materials;
    load_initial_data();

    //auto page = add_options_page(L("Material"), "");

    //auto optgroup = page->new_optgroup(L("Material"));
    //optgroup->append_single_option_line("material_colour");
    //optgroup->append_single_option_line("bottle_cost");
    //optgroup->append_single_option_line("bottle_volume");
    //optgroup->append_single_option_line("bottle_weight");
    //optgroup->append_single_option_line("material_density");

    //optgroup->m_on_change = [this, optgroup](t_config_option_key opt_key, boost::any value)
    //{
    //    if (opt_key == "material_colour") {
    //        update_dirty();
    //        on_value_change(opt_key, value);
    //        return;
    //    }

    //    DynamicPrintConfig new_conf = *m_config;

    //    if (opt_key == "bottle_volume") {
    //        double new_bottle_weight =  boost::any_cast<double>(value)*(new_conf.option("material_density")->getFloat() / 1000);
    //        new_conf.set_key_value("bottle_weight", new ConfigOptionFloat(new_bottle_weight));
    //    }
    //    if (opt_key == "bottle_weight") {
    //        double new_bottle_volume =  boost::any_cast<double>(value)/new_conf.option("material_density")->getFloat() * 1000;
    //        new_conf.set_key_value("bottle_volume", new ConfigOptionFloat(new_bottle_volume));
    //    }
    //    if (opt_key == "material_density") {
    //        double new_bottle_volume = new_conf.option("bottle_weight")->getFloat() / boost::any_cast<double>(value) * 1000;
    //        new_conf.set_key_value("bottle_volume", new ConfigOptionFloat(new_bottle_volume));
    //    }

    //    load_config(new_conf);

    //    update_dirty();

    //    // BBS
    //    // Change of any from those options influences for an update of "Sliced Info"
    //    //wxGetApp().sidebar().Layout();
    //};

    //optgroup = page->new_optgroup(L("Layers"));
    //optgroup->append_single_option_line("initial_layer_height");

    //optgroup = page->new_optgroup(L("Exposure"));
    //optgroup->append_single_option_line("exposure_time");
    //optgroup->append_single_option_line("initial_exposure_time");

    //optgroup = page->new_optgroup(L("Corrections"));
    //auto line = Line{ m_config->def()->get("material_correction")->full_label, "" };
    //for (auto& axis : { "X", "Y", "Z" }) {
    //    auto opt = optgroup->get_option(std::string("material_correction_") + char(std::tolower(axis[0])));
    //    opt.opt.label = axis;
    //    line.append_option(opt);
    //}

    //optgroup->append_line(line);

    //page = add_options_page(L("Dependencies"), "wrench.png");
    //optgroup = page->new_optgroup(L("Profile dependencies"));

    //create_line_with_widget(optgroup.get(), "compatible_printers", "", [this](wxWindow* parent) {
    //    return compatible_widget_create(parent, m_compatible_printers);
    //});
    //
    //Option option = optgroup->get_option("compatible_printers_condition");
    //option.opt.full_width = true;
    //optgroup->append_single_option_line(option);

    //create_line_with_widget(optgroup.get(), "compatible_prints", "", [this](wxWindow* parent) {
    //    return compatible_widget_create(parent, m_compatible_prints);
    //});

    //option = optgroup->get_option("compatible_prints_condition");
    //option.opt.full_width = true;
    //optgroup->append_single_option_line(option);

    //build_preset_description_line(optgroup.get());

    //page = add_options_page(L("Material printing profile"), "printer.png");
    //optgroup = page->new_optgroup(L("Material printing profile"));
    //option = optgroup->get_option("material_print_speed");
    //optgroup->append_single_option_line(option);
}

// Reload current config (aka presets->edited_preset->config) into the UI fields.
void TabSLAMaterial::reload_config()
{
    this->compatible_widget_reload(m_compatible_printers);
    this->compatible_widget_reload(m_compatible_prints);
    Tab::reload_config();
}

void TabSLAMaterial::toggle_options()
{
    const Preset &current_printer = m_preset_bundle->printers.get_edited_preset();
    std::string model = current_printer.config.opt_string("printer_model");
    m_config_manipulation.toggle_field("material_print_speed", model != "SL1", -1, _L("Material print speed cannot be edited for the SL1 printer."));
}

void TabSLAMaterial::update()
{
    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptFFF)
        return;

    update_description_lines();
    Layout();

// #ys_FIXME. Just a template for this function
//     m_update_cnt++;
//     ! something to update
//     m_update_cnt--;
//
//     if (m_update_cnt == 0)
        wxGetApp().mainframe->on_config_changed(m_config);
}

void TabSLAPrint::build()
{
    m_presets = &m_preset_bundle->sla_prints;
    load_initial_data();

//    auto page = add_options_page(L("Layers and perimeters"), "layers");
//
//    auto optgroup = page->new_optgroup(L("Layers"));
//    optgroup->append_single_option_line("layer_height");
//    optgroup->append_single_option_line("faded_layers");
//
//    page = add_options_page(L("Supports"), "support"/*"sla_supports"*/);
//    optgroup = page->new_optgroup(L("Supports"));
//    optgroup->append_single_option_line("supports_enable");
//
//    optgroup = page->new_optgroup(L("Support head"));
//    optgroup->append_single_option_line("support_head_front_diameter");
//    optgroup->append_single_option_line("support_head_penetration");
//    optgroup->append_single_option_line("support_head_width");
//
//    optgroup = page->new_optgroup(L("Support pillar"));
//    optgroup->append_single_option_line("support_pillar_diameter");
//    optgroup->append_single_option_line("support_small_pillar_diameter_percent");
//    optgroup->append_single_option_line("support_max_bridges_on_pillar");
//
//    optgroup->append_single_option_line("support_pillar_connection_mode");
//    optgroup->append_single_option_line("support_buildplate_only");
//    // TODO: This parameter is not used at the moment.
//    // optgroup->append_single_option_line("support_pillar_widening_factor");
//    optgroup->append_single_option_line("support_base_diameter");
//    optgroup->append_single_option_line("support_base_height");
//    optgroup->append_single_option_line("support_base_safety_distance");
//
//    // Mirrored parameter from Pad page for toggling elevation on the same page
//    optgroup->append_single_option_line("support_object_elevation");
//
//    Line line{ "", "" };
//    line.full_width = 1;
//    line.widget = [this](wxWindow* parent) {
//        return description_line_widget(parent, &m_support_object_elevation_description_line);
//    };
//    optgroup->append_line(line);
//
//    optgroup = page->new_optgroup(L("Connection of the support sticks and junctions"));
//    optgroup->append_single_option_line("support_critical_angle");
//    optgroup->append_single_option_line("support_max_bridge_length");
//    optgroup->append_single_option_line("support_max_pillar_link_distance");
//
//    optgroup = page->new_optgroup(L("Automatic generation"));
//    optgroup->append_single_option_line("support_points_density_relative");
//    optgroup->append_single_option_line("support_points_minimal_distance");
//
//    page = add_options_page(L("Pad"), "");
//    optgroup = page->new_optgroup(L("Pad"));
//    optgroup->append_single_option_line("pad_enable");
//    optgroup->append_single_option_line("pad_wall_thickness");
//    optgroup->append_single_option_line("pad_wall_height");
//    optgroup->append_single_option_line("pad_brim_size");
//    optgroup->append_single_option_line("pad_max_merge_distance");
//    // TODO: Disabling this parameter for the beta release
////    optgroup->append_single_option_line("pad_edge_radius");
//    optgroup->append_single_option_line("pad_wall_slope");
//
//    optgroup->append_single_option_line("pad_around_object");
//    optgroup->append_single_option_line("pad_around_object_everywhere");
//    optgroup->append_single_option_line("pad_object_gap");
//    optgroup->append_single_option_line("pad_object_connector_stride");
//    optgroup->append_single_option_line("pad_object_connector_width");
//    optgroup->append_single_option_line("pad_object_connector_penetration");
//
//    page = add_options_page(L("Hollowing"), "hollowing");
//    optgroup = page->new_optgroup(L("Hollowing"));
//    optgroup->append_single_option_line("hollowing_enable");
//    optgroup->append_single_option_line("hollowing_min_thickness");
//    optgroup->append_single_option_line("hollowing_quality");
//    optgroup->append_single_option_line("hollowing_closing_distance");
//
//    page = add_options_page(L("Advanced"), "advanced");
//    optgroup = page->new_optgroup(L("Slicing"));
//    optgroup->append_single_option_line("slice_closing_radius");
//    optgroup->append_single_option_line("slicing_mode");
//
//    page = add_options_page(L("Output options"), "output+page_white");
//    optgroup = page->new_optgroup(L("Output file"));
//    Option option = optgroup->get_option("filename_format");
//    option.opt.full_width = true;
//    optgroup->append_single_option_line(option);
//
//    page = add_options_page(L("Dependencies"), "advanced");
//    optgroup = page->new_optgroup(L("Profile dependencies"));
//
//    create_line_with_widget(optgroup.get(), "compatible_printers", "", [this](wxWindow* parent) {
//        return compatible_widget_create(parent, m_compatible_printers);
//    });
//
//    option = optgroup->get_option("compatible_printers_condition");
//    option.opt.full_width = true;
//    optgroup->append_single_option_line(option);
//
//    build_preset_description_line(optgroup.get());
}

// Reload current config (aka presets->edited_preset->config) into the UI fields.
void TabSLAPrint::reload_config()
{
    this->compatible_widget_reload(m_compatible_printers);
    Tab::reload_config();
}

void TabSLAPrint::update_description_lines()
{
    Tab::update_description_lines();

    //if (m_active_page && m_active_page->title() == "Supports")
    //{
    //    bool is_visible = m_config->def()->get("support_object_elevation")->mode <= m_mode;
    //    if (m_support_object_elevation_description_line)
    //    {
    //        m_support_object_elevation_description_line->Show(is_visible);
    //        if (is_visible)
    //        {
    //            bool elev = !m_config->opt_bool("pad_enable") || !m_config->opt_bool("pad_around_object");
    //            m_support_object_elevation_description_line->SetText(elev ? "" :
    //                from_u8((boost::format(_u8L("\"%1%\" is disabled because \"%2%\" is on in \"%3%\" category.\n"
    //                    "To enable \"%1%\", please switch off \"%2%\""))
    //                    % _L("Object elevation") % _L("Pad around object") % _L("Pad")).str()));
    //        }
    //    }
    //}
}

void TabSLAPrint::toggle_options()
{
    if (m_active_page)
        m_config_manipulation.toggle_print_sla_options(m_config);
}

void TabSLAPrint::update()
{
    if (m_preset_bundle->printers.get_selected_preset().printer_technology() == ptFFF)
        return;

    m_update_cnt++;

    m_config_manipulation.update_print_sla_config(m_config, true);

    update_description_lines();
    //BBS: GUI refactor
    //Layout();
    m_parent->Layout();

    m_update_cnt--;

    if (m_update_cnt == 0) {
        toggle_options();

        // update() could be called during undo/redo execution
        // Update of objectList can cause a crash in this case (because m_objects doesn't match ObjectList)
        if (!wxGetApp().plater()->inside_snapshot_capture())
            wxGetApp().obj_list()->update_and_show_object_settings_item();

        wxGetApp().mainframe->on_config_changed(m_config);
    }
}

void TabSLAPrint::clear_pages()
{
    Tab::clear_pages();

    m_support_object_elevation_description_line = nullptr;
}

ConfigManipulation Tab::get_config_manipulation()
{
    auto load_config = [this]()
    {
        update_dirty();
        // Initialize UI components with the config values.
        reload_config();
        update();
    };

    auto cb_toggle_field = [this](const t_config_option_key& opt_key, bool toggle, int opt_index, const wxString& reason) {
        return toggle_option(opt_key, toggle, opt_index >= 0 ? opt_index + 256 : opt_index, reason);
    };

    auto cb_toggle_line = [this](const t_config_option_key &opt_key, bool toggle, int opt_index, const wxString& reason) {
        return toggle_line(opt_key, toggle, opt_index >= 0 ? opt_index + 256 : opt_index, reason);
    };

    auto cb_set_option_label = [this](const t_config_option_key &opt_key, const wxString &label, int opt_index) {
        return set_option_label(opt_key, label, opt_index >= 0 ? opt_index + 256 : opt_index);
    };

    auto cb_value_change = [this](const std::string& opt_key, const boost::any& value) {
        return on_value_change(opt_key, value);
    };

    return ConfigManipulation(load_config, cb_toggle_field, cb_toggle_line, cb_value_change, nullptr, this, cb_set_option_label);
}


} // GUI
} // Slic3r
