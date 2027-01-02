#include "SavePresetDialog.hpp"

#include <cassert>
#include <boost/algorithm/string/predicate.hpp>
#include <cstddef>
#include "libslic3r/Preset.hpp"
#include "slic3r/GUI/Field.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <utility>
#include "slic3r/GUI/Widgets/RadioGroup.hpp"
#include "libslic3r/Config.hpp"
#include "slic3r/GUI/Widgets/LabeledCheckBox.hpp"
#include <cstring>
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/OptionsGroup.hpp"
#include <vector>
#include <optional>
#include <string>
#include <set>
#include <algorithm>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>
#include <boost/format.hpp>

#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/colour.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/tglbtn.h>
#include <wx/toplevel.h>
#include <wx/wupdlock.h>

#include "libslic3r/PresetBundle.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "format.hpp"
#include "Tab.hpp"
#include "UnsavedChangesDialog.hpp"

#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"

namespace Slic3r { namespace GUI {

#define BORDER_W 10

//-----------------------------------------------
//          SavePresetDialog::Item
//-----------------------------------------------

SavePresetDialog::Item::Item(Preset::Type type, const std::string &suffix, wxBoxSizer *sizer, SavePresetDialog *parent) : m_type(type), m_parent(parent)
{
    Tab *tab = wxGetApp().get_tab(m_type);
    assert(tab);
    m_presets = tab->get_presets();

    const Preset &sel_preset  = m_presets->get_selected_preset();
    std::string   preset_name = sel_preset.is_default ? _u8L("Untitled") : sel_preset.is_system ? (boost::format(("%1% - %2%")) % sel_preset.name % suffix).str() : sel_preset.is_from_bundle() && !sel_preset.alias.empty() ? sel_preset.alias : sel_preset.name;

    // if name contains extension
    if (boost::iends_with(preset_name, ".ini")) {
        size_t len = preset_name.length() - 4;
        preset_name.resize(len);
    }

    std::vector<std::string> values;
    for (const Preset &preset : *m_presets) {
        // BBS: add project embedded preset logic and refine is_external
        if (preset.is_default || preset.is_system)
            // if (preset.is_default || preset.is_system || preset.is_external)
            continue;
        values.push_back(preset.name);
    }

    wxStaticText *label_top = new wxStaticText(m_parent, wxID_ANY, from_u8((boost::format(_utf8(L("Save %s as"))) % into_u8(tab->title())).str()));
    label_top->SetFont(::Label::Body_14);
    label_top->SetForegroundColour(wxColour(38,46,48));


    //    m_valid_bmp = new wxStaticBitmap(m_parent, wxID_ANY, create_scaled_bitmap("blank_16", m_parent));
    //
    //    m_combo = new wxComboBox(m_parent, wxID_ANY, from_u8(preset_name), wxDefaultPosition, wxSize(35 * wxGetApp().em_unit(), -1));
    //    for (const std::string& value : values)
    //        m_combo->Append(from_u8(value));
    //
    //    m_combo->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { update(); });
    //#ifdef __WXOSX__
    //    // Under OSX wxEVT_TEXT wasn't invoked after change selection in combobox,
    //    // So process wxEVT_COMBOBOX too
    //    m_combo->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { update(); });
    //#endif //__WXOSX__
    //    wxBoxSizer *combo_sizer = new wxBoxSizer(wxHORIZONTAL);
    //    combo_sizer->Add(m_valid_bmp, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, BORDER_W);
    //    combo_sizer->Add(m_combo, 1, wxEXPAND, BORDER_W);



    wxBoxSizer *input_sizer_h = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *input_sizer_v  = new wxBoxSizer(wxVERTICAL);

    /*m_input_ctrl = new wxTextCtrl(this, wxID_ANY, from_u8(preset_name), wxDefaultPosition, wxDefaultSize,wxBORDER_NONE);*/


    m_input_ctrl = new ::TextInput(parent, from_u8(preset_name), wxEmptyString, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    StateColor input_bg(std::pair<wxColour, int>(wxColour("#F0F0F1"), StateColor::Disabled), std::pair<wxColour, int>(*wxWHITE, StateColor::Enabled));
    m_input_ctrl->SetBackgroundColor(input_bg);
    m_input_ctrl->Bind(wxEVT_TEXT, [this](wxCommandEvent &) { update(); });
    m_input_ctrl->SetMinSize(wxSize(SAVE_PRESET_DIALOG_INPUT_SIZE));
    m_input_ctrl->SetMaxSize(wxSize(SAVE_PRESET_DIALOG_INPUT_SIZE));


    input_sizer_v->Add(m_input_ctrl, 1, wxEXPAND, 0);
    input_sizer_h->Add(input_sizer_v, 1, wxALIGN_CENTER, 0);
    input_sizer_h->Layout();

    m_valid_label = new wxStaticText(m_parent, wxID_ANY, "");
    m_valid_label->SetForegroundColour(wxColor(255, 111, 0));

    sizer->Add(label_top, 0, wxEXPAND | wxLEFT | wxTOP, BORDER_W);
    sizer->AddSpacer(FromDIP(5));
    sizer->Add(input_sizer_h, 0, wxALIGN_CENTER|wxLEFT|wxRIGHT, BORDER_W);
    sizer->AddSpacer(FromDIP(5));
    sizer->Add(m_valid_label, 0, wxEXPAND | wxLEFT | wxRIGHT, BORDER_W);

    if (m_type == Preset::TYPE_PRINTER) m_parent->add_info_for_edit_ph_printer(sizer);

    // ORCA RadioGroup
    m_radio_group = new RadioGroup(m_parent, {
        _L("User Preset"),          // 0
        _L("Preset Inside Project") // 1
    }, wxVERTICAL);

    sizer->Add(m_radio_group, 0, wxEXPAND | wxTOP | wxLEFT, BORDER_W);

    // A new user copy of a system preset inherits from the selected system preset.
    const std::string parent_name = sel_preset.is_system ? sel_preset.name : sel_preset.inherits();
    const bool        has_parent  = m_has_parent = !parent_name.empty();

    const Preset *parent_preset = has_parent ? m_presets->get_selected_preset_parent() : nullptr;
    if (parent_preset != nullptr) {
        m_kept_keys = m_presets->get_edited_preset().kept_keys;
        m_keep_label = new Label(parent, wxEmptyString);
        m_keep_btn   = new ScalableButton(parent, wxID_ANY, "edit");
        const wxString tooltip = _L("Choose inherited settings that keep their current value when an update changes the parent preset.");
        m_keep_label->SetToolTip(tooltip);
        m_keep_btn->SetToolTip(tooltip);

        auto keep_sizer = new wxBoxSizer(wxHORIZONTAL);
        keep_sizer->Add(m_keep_label, 0, wxALIGN_CENTER_VERTICAL);
        keep_sizer->Add(m_keep_btn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRESERVE_SPACE_EVEN_IF_HIDDEN, FromDIP(5));
        sizer->Add(keep_sizer, 0, wxTOP | wxLEFT, BORDER_W);
        update_keep_label();
    }

    wxBoxSizer *source_sizer = nullptr;
    if (m_type == Preset::TYPE_PRINTER) {
        m_source_printers = m_presets->get_edited_preset().config.option<ConfigOptionStrings>("preset_source_printers", true)->values;
        if (m_source_printers.empty() && has_parent)
            m_source_printers = {parent_name};
        m_source_label  = new Label(parent, wxEmptyString);
        auto source_btn = new ScalableButton(parent, wxID_ANY, "edit");
        const wxString tooltip = _L("This printer also offers the filaments and processes made for these printers.");
        m_source_label->SetToolTip(tooltip);
        source_btn->SetToolTip(tooltip);
        source_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
            std::vector<std::string> names = m_source_printers;
            const bool               had_all = uses_all_printers();
            bool                     all     = had_all;
            if (!Tab::choose_presets(m_parent, Preset::TYPE_PRINTER, _L("Select printers"), _L("Filaments and processes from other printers"),
                                     names, all))
                return;
            // All keeps the names picked before it, so that their vendors stay installed.
            if (!all)
                m_source_printers = names;
            else if (!had_all)
                m_source_printers.insert(m_source_printers.begin(), ALL_PRINTERS);
            update_source_label();
        });

        source_sizer = new wxBoxSizer(wxHORIZONTAL);
        source_sizer->Add(m_source_label, 0, wxALIGN_CENTER_VERTICAL);
        source_sizer->Add(source_btn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(5));
    }

    wxBoxSizer *detach_sizer = nullptr;
    if (parent->m_mode == comDevelop || (m_keep_btn && parent->m_mode >= comSimple)) {
        auto detach_checkbox = new LabeledCheckBox(parent, has_parent ? _L("Detach from parent") : _L("Save without parent"));
        detach_checkbox->SetToolTip(_L("Copies all inherited values from the parent into this preset and removes the parent relationship. Presets compatible only with the parent may become unsupported."));

        const wxString parent_text = has_parent ? from_u8(parent_name) : _L("Unique preset");
        auto parent_label          = new wxStaticText(parent, wxID_ANY, parent_text);
        parent_label->SetFont(::Label::Body_12);
        parent_label->SetForegroundColour(wxColour("#6B6B6B"));
        parent_label->SetToolTip(has_parent ? _L("Parent preset") : _L("This preset does not inherit from another preset."));

        detach_sizer = new wxBoxSizer(wxVERTICAL);
        detach_sizer->Add(detach_checkbox, 0, wxTOP | wxLEFT, BORDER_W);
        detach_sizer->AddSpacer(FromDIP(5));
        detach_sizer->Add(parent_label, 0, wxEXPAND | wxLEFT, BORDER_W + FromDIP(24));
        detach_sizer->AddSpacer(FromDIP(5));
        sizer->Add(detach_sizer, 0, wxEXPAND);
        // Below Developer mode it is offered once every inherited setting is kept.
        sizer->Show(detach_sizer, parent->m_mode == comDevelop);

        // Set initial state (unchecked by default)
        detach_checkbox->SetValue(m_detach);
        // Bind the checkbox event to update the detach state for this item
        detach_checkbox->Bind(wxEVT_CHECKBOX, [this, sizer, source_sizer](wxCommandEvent& event) {
            m_detach = event.IsChecked();
            if (m_keep_btn)
                m_keep_btn->Show(!m_detach);
            if (source_sizer) {
                sizer->Show(source_sizer, picks_source_printers());
                m_parent->layout();
            }
            event.Skip();
        });
    }

    if (source_sizer) {
        sizer->Add(source_sizer, 0, wxTOP | wxLEFT, BORDER_W);
        sizer->Show(source_sizer, picks_source_printers());
        update_source_label();
    }

    if (m_keep_btn)
        m_keep_btn->Bind(wxEVT_BUTTON, [this, parent_preset, sizer, detach_sizer](wxCommandEvent &) {
            KeepInheritedDialog dlg(m_parent, m_presets->get_edited_preset(), *parent_preset, m_kept_keys);
            if (dlg.ShowModal() != wxID_OK)
                return;
            m_kept_keys = dlg.kept_keys();
            if (detach_sizer)
                sizer->Show(detach_sizer, m_parent->m_mode == comDevelop || dlg.all_kept());
            update_keep_label();
        });

    m_radio_group->Bind(wxEVT_COMMAND_RADIOBOX_SELECTED, [this](wxCommandEvent &e) {
        m_save_to_project = m_radio_group->GetSelection() == 1;
    });

    bool is_project_embedded = m_presets->get_edited_preset().is_project_embedded;
    m_radio_group->SetSelection(is_project_embedded ? 1 : 0);

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", create item: type" << Preset::get_type_string(m_type) << ", preset " << m_preset_name
                            << ", is_project_embedded = " << is_project_embedded;
    update();
}

PresetNameStatus check_preset_name(const PresetCollection &presets, const std::string &name, wxString &info_line)
{
    info_line.clear();

    static const char *unusable_symbols = "<>[]:/\\|?*\"";
    if (name.find_first_of(unusable_symbols) != std::string::npos) {
        info_line = _L("Name is invalid;") + "\n" + _L("illegal characters:") + " " + unusable_symbols;
        return PresetNameStatus::Invalid;
    }

    if (name.find(PresetCollection::get_suffix_modified()) != std::string::npos) {
        info_line = _L("Name is invalid;") + "\n" + _L("illegal suffix:") + "\n\t" + from_u8(PresetCollection::get_suffix_modified());
        return PresetNameStatus::Invalid;
    }

    if (name == "Default Setting" || name == PresetBundle::ORCA_DEFAULT_FILAMENT_PLACEHOLDER || name == "Default Printer") {
        info_line = _L("Name is unavailable.");
        return PresetNameStatus::Invalid;
    }

    const Preset *existing = presets.find_preset(name, false);
    if (existing && !existing->can_overwrite()) {
        info_line = _L("Overwriting a system profile is not allowed.");
        return PresetNameStatus::Invalid;
    }

    if (existing && name != presets.get_selected_preset_name()) {
        if (existing->is_compatible)
            info_line = from_u8((boost::format(_u8L("Preset \"%1%\" already exists.")) % name).str());
        else
            info_line = from_u8((boost::format(_u8L("Preset \"%1%\" already exists and is incompatible with the current printer.")) % name).str());
        info_line += "\n" + _L("Please note that saving will overwrite the current preset.");
        return PresetNameStatus::Warning;
    }

    if (name.empty()) {
        info_line = _L("The name field is not allowed to be empty.");
        return PresetNameStatus::Invalid;
    }

    // Control characters (ASCII 0-31 and DEL) can come in through copy and paste, mostly tabs and line feeds.
    if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; })) {
        info_line = _L("Name is invalid;\ncontrol characters are not allowed.");
        return PresetNameStatus::Invalid;
    }

    // Windows reserved device names, case-insensitive. "CON.foo.json" is reserved too, so only the part
    // before the first dot counts. Windows 11 relaxed this, but earlier versions still refuse these names.
    {
        std::string base = name.substr(0, name.find('.'));
        while (!base.empty() && base.back() == ' ')
            base.pop_back();
        boost::to_upper(base);

        static const std::set<std::string> reserved = {
            "CON",  "PRN",  "AUX",  "NUL",
            "COM0", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT0", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
        if (reserved.count(base) > 0) {
            info_line = _L("The name is a reserved system name.");
            return PresetNameStatus::Invalid;
        }
    }

    // Keeps "<name>.json.<pid>.<n>.tmp" within the Linux 255-byte file name limit and, with the data
    // folder path, the Windows 260 UTF-16 unit path limit.
    size_t utf16_units = 0;
    for (unsigned char c : name)
        if ((c & 0xC0) != 0x80)
            utf16_units += c >= 0xF0 ? 2 : 1; // a 4-byte UTF-8 character is a UTF-16 surrogate pair
    if (name.size() > 230 || utf16_units > 150) {
        info_line = _L("The name is too long.");
        return PresetNameStatus::Invalid;
    }

    if (name.front() == ' ') {
        info_line = _L("The name is not allowed to start with a space.");
        return PresetNameStatus::Invalid;
    }

    if (name.back() == ' ') {
        info_line = _L("The name is not allowed to end with a space.");
        return PresetNameStatus::Invalid;
    }

    if (presets.get_preset_name_by_alias(name) != name) {
        info_line = _L("The name cannot be the same as a preset alias name.");
        return PresetNameStatus::Invalid;
    }

    return PresetNameStatus::Valid;
}

std::optional<bool> locked_save_location(const PresetCollection &presets, const std::string &name)
{
    const Preset *existing = presets.find_preset(name, false);
    return existing != nullptr ? std::optional<bool>(existing->is_project_embedded) : std::nullopt;
}

void SavePresetDialog::Item::update()
{
    m_preset_name = into_u8(m_input_ctrl->GetTextCtrl()->GetValue());

    wxString                 info_line;
    const PresetNameStatus   status = check_preset_name(*m_presets, m_preset_name, info_line);
    m_valid_type = status == PresetNameStatus::Invalid ? NoValid : status == PresetNameStatus::Warning ? Warning : Valid;

    // BBS: add project embedded presets logic
    if (const std::optional<bool> locked = locked_save_location(*m_presets, m_preset_name)) { // ORCA RadioGroup
        m_radio_group->SetSelection(*locked ? 1 : 0);
        m_save_to_project = *locked;
        m_radio_group->Disable();
    } else {
        m_radio_group->Enable();
        m_radio_group->SetSelection(m_save_to_project ? 1 : 0);
    }

    m_valid_label->SetLabel(info_line);
    m_valid_label->Show(!info_line.IsEmpty());

    if (!m_ok_btn)
        m_ok_btn = static_cast<Button*>(wxWindow::FindWindowById(wxID_OK, m_parent));
    if (m_ok_btn){
        if(m_valid_type == NoValid && m_ok_btn->IsEnabled())
            m_ok_btn->Disable();
        else if(m_valid_type != NoValid && !m_ok_btn->IsEnabled())
            m_ok_btn->Enable();
    }

    // update_valid_bmp();

    if (m_type == Preset::TYPE_PRINTER) m_parent->update_info_for_edit_ph_printer(m_preset_name);

    m_parent->layout();
}

void SavePresetDialog::Item::update_keep_label()
{
    // TRN %1% is how many inherited settings keep their value when the parent preset changes.
    m_keep_label->SetLabel(format_wxstr(_L("Kept inherited values (%1%)"), m_kept_keys.size()));
    m_parent->layout();
}

bool SavePresetDialog::Item::uses_all_printers() const
{
    return std::find(m_source_printers.begin(), m_source_printers.end(), ALL_PRINTERS) != m_source_printers.end();
}

void SavePresetDialog::Item::update_source_label()
{
    if (uses_all_printers())
        m_source_label->SetLabel(_L("Filaments and processes from all printers"));
    else
        // TRN %1% is how many printers were picked. This printer also offers the filaments and processes made for them.
        m_source_label->SetLabel(format_wxstr(_L("Filaments and processes from other printers (%1%)"), m_source_printers.size()));
    m_parent->layout();
}

void SavePresetDialog::Item::update_valid_bmp()
{
    std::string bmp_name = m_valid_type == Warning ? "obj_warning" : m_valid_type == NoValid ? "cross" : "blank_16";
    m_valid_bmp->SetBitmap(create_scaled_bitmap(bmp_name, m_parent));
}

void SavePresetDialog::Item::DoSetSize(int x, int y, int width, int height, int sizeFlags /*= wxSIZE_AUTO*/)
{
    wxWindow::DoSetSize(x, y, width, height, sizeFlags);
}

//-----------------------------------------------
//          SavePresetDialog
//-----------------------------------------------

SavePresetDialog::SavePresetDialog(wxWindow* parent, Preset::Type type, int mode, std::string suffix)
    : DPIDialog(parent, wxID_ANY, _L("Save preset"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX), m_mode(mode)
{
    build(std::vector<Preset::Type>{type}, suffix);
    wxGetApp().UpdateDlgDarkUI(this);
}

SavePresetDialog::SavePresetDialog(wxWindow* parent, std::vector<Preset::Type> types, int mode, std::string suffix)
    : DPIDialog(parent, wxID_ANY, _L("Save preset"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX), m_mode(mode)
{
    build(types, suffix);
    wxGetApp().UpdateDlgDarkUI(this);
}

SavePresetDialog::~SavePresetDialog()
{
    for (auto item : m_items) { delete item; }
}

void SavePresetDialog::build(std::vector<Preset::Type> types, std::string suffix)
{
    // def setting
    SetBackgroundColour(SAVE_PRESET_DIALOG_DEF_COLOUR);
    SetFont(wxGetApp().normal_font());

    if (suffix.empty()) suffix = _u8L_CONTEXT(L_CONTEXT("Copy", "PresetName"), "PresetName");

    wxBoxSizer *m_Sizer_main = new wxBoxSizer(wxVERTICAL);

    m_presets_sizer = new wxBoxSizer(wxVERTICAL);

    // create dialog buttons before item to make it available for changing enable/disable
    auto dlg_btns = new DialogButtons(this, {"OK", "Cancel"});
    dlg_btns->GetOK()->Bind(wxEVT_BUTTON, &SavePresetDialog::accept, this);
    dlg_btns->GetCANCEL()->Bind(wxEVT_BUTTON, &SavePresetDialog::on_select_cancel, this);

    // Add first item
    for (Preset::Type type : types) AddItem(type, suffix);

    m_Sizer_main->Add(m_presets_sizer, 0, wxEXPAND | wxALL, BORDER_W);
    m_Sizer_main->Add(dlg_btns, 0, wxEXPAND);

    SetSizer(m_Sizer_main);
    m_Sizer_main->SetSizeHints(this);

    this->Centre(wxBOTH);
}

void SavePresetDialog::on_select_cancel(wxCommandEvent &event)
{
    EndModal(wxID_CANCEL);
}

void SavePresetDialog::AddItem(Preset::Type type, const std::string &suffix) { m_items.emplace_back(new Item{type, suffix, m_presets_sizer, this}); }

std::string SavePresetDialog::get_name() { return m_items.front()->preset_name(); }

std::string SavePresetDialog::get_name(Preset::Type type)
{
    for (const Item *item : m_items)
        if (item->type() == type) return item->preset_name();
    return "";
}

void SavePresetDialog::input_name_from_other(std::string new_preset_name) {
    //only work for one-item
    Item* curr_item = m_items[0];
    curr_item->m_input_ctrl->GetTextCtrl()->SetValue(new_preset_name);
}

void SavePresetDialog::confirm_from_other() {
    for (Item *item : m_items)
        if (item->type() == Preset::TYPE_PRINTER) update_physical_printers(m_action, item->preset_name());
}

// BBS: add project relate
bool SavePresetDialog::get_save_to_project_selection(Preset::Type type)
{
    for (const Item *item : m_items)
        if (item->type() == type) return item->save_to_project();
    return false;
}

bool SavePresetDialog::get_detach_value(Preset::Type type)
{
    for (const Item* item : m_items)
        if (item->type() == type)
            return item->is_detached();
    return false;
}

bool SavePresetDialog::enable_ok_btn() const
{
    for (const Item *item : m_items)
        if (!item->is_valid()) return false;

    return true;
}

void SavePresetDialog::add_info_for_edit_ph_printer(wxBoxSizer *sizer)
{
    PhysicalPrinterCollection &printers = wxGetApp().preset_bundle->physical_printers;
    m_ph_printer_name                   = printers.get_selected_printer_name();
    m_old_preset_name                   = printers.get_selected_printer_preset_name();

    wxString msg_text = from_u8((boost::format(_u8L("Printer \"%1%\" is selected with preset \"%2%\"")) %
                                 m_ph_printer_name % m_old_preset_name)
                                    .str());
    m_label           = new wxStaticText(this, wxID_ANY, msg_text);
    m_label->SetFont(wxGetApp().bold_font());

    m_action      = ChangePreset;
    m_radio_sizer = new wxBoxSizer(wxHORIZONTAL);

    wxStaticBox *action_stb = new wxStaticBox(this, wxID_ANY, "");
    if (!wxOSX) action_stb->SetBackgroundStyle(wxBG_STYLE_PAINT);
    action_stb->SetFont(wxGetApp().bold_font());

    wxStaticBoxSizer *stb_sizer = new wxStaticBoxSizer(action_stb, wxVERTICAL);
    for (int id = 0; id < 3; id++) {
        wxRadioButton *btn = new wxRadioButton(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, id == 0 ? wxRB_GROUP : 0);
        btn->SetValue(id == int(ChangePreset));
        btn->Bind(wxEVT_RADIOBUTTON, [this, id](wxCommandEvent &) { m_action = (ActionType) id; });
        stb_sizer->Add(btn, 0, wxEXPAND | wxTOP, 5);
    }
    m_radio_sizer->Add(stb_sizer, 1, wxEXPAND | wxTOP, 2 * BORDER_W);

    sizer->Add(m_label, 0, wxEXPAND | wxLEFT | wxTOP, 3 * BORDER_W);
    sizer->Add(m_radio_sizer, 1, wxEXPAND | wxLEFT, 3 * BORDER_W);
}

void SavePresetDialog::update_info_for_edit_ph_printer(const std::string &preset_name)
{
    bool show = wxGetApp().preset_bundle->physical_printers.has_selection() && m_old_preset_name != preset_name;

    m_label->Show(show);
    m_radio_sizer->ShowItems(show);
    if (!show) {
        this->SetMinSize(wxSize(100, 50));
        return;
    }

    if (wxSizerItem *sizer_item = m_radio_sizer->GetItem(size_t(0))) {
        if (wxStaticBoxSizer *stb_sizer = static_cast<wxStaticBoxSizer *>(sizer_item->GetSizer())) {
            wxString msg_text = format_wxstr(_L("Please choose an action with \"%1%\" preset after saving."), preset_name);
            stb_sizer->GetStaticBox()->SetLabel(msg_text);

            wxString choices[] = {format_wxstr(_L("For \"%1%\", change \"%2%\" to \"%3%\" "), m_ph_printer_name, m_old_preset_name, preset_name),
                                  format_wxstr(_L("For \"%1%\", add \"%2%\" as a new preset"), m_ph_printer_name, preset_name),
                                  format_wxstr(_L("Simply switch to \"%1%\""), preset_name)};

            size_t n = 0;
            for (const wxString &label : choices) stb_sizer->GetItem(n++)->GetWindow()->SetLabel(label);
        }
        Refresh();
    }
}

void SavePresetDialog::layout()
{
    this->Layout();
    this->Fit();
}

void SavePresetDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    const int &em = em_unit();

    //for (Item *item : m_items) item->update_valid_bmp();
    for (Item *item : m_items)
        if (item->m_keep_btn) item->m_keep_btn->msw_rescale();

    // const wxSize& size = wxSize(45 * em, 35 * em);
    //SetMinSize(/*size*/ wxSize(100, 50));

    Fit();
    Refresh();
}

void SavePresetDialog::update_physical_printers(ActionType action, const std::string &preset_name)
{
    if (action == UndefAction) return;

    PhysicalPrinterCollection &physical_printers = wxGetApp().preset_bundle->physical_printers;
    if (!physical_printers.has_selection()) return;

    std::string printer_preset_name = physical_printers.get_selected_printer_preset_name();

    if (action == Switch)
        // unselect physical printer, if it was selected
        physical_printers.unselect_printer();
    else {
        PhysicalPrinter printer = physical_printers.get_selected_printer();

        if (action == ChangePreset) printer.delete_preset(printer_preset_name);

        if (printer.add_preset(preset_name)) physical_printers.save_printer(printer);

        physical_printers.select_printer(printer.get_full_name(preset_name));
    }
}

void SavePresetDialog::accept(wxCommandEvent &event)
{
    for (Item *item : m_items) {
        if (item->type() == Preset::TYPE_PRINTER) update_physical_printers(m_action, item->preset_name());
        if (item->m_keep_btn) item->m_presets->get_edited_preset().kept_keys = item->m_kept_keys;
        if (item->picks_source_printers())
            item->m_presets->get_edited_preset().config.option<ConfigOptionStrings>("preset_source_printers", true)->values = item->m_source_printers;
    }

    EndModal(wxID_OK);
}

}} // namespace Slic3r::GUI
