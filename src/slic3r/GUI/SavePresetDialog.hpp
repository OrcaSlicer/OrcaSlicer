#ifndef slic3r_SavePresetDialog_hpp_
#define slic3r_SavePresetDialog_hpp_

//#include <wx/gdicmn.h>

#include "libslic3r/Preset.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "GUI_Utils.hpp"
#include <optional>
#include <set>
#include <string>
#include <wx/anybutton.h>
#include <wx/sizer.h>
#include <wx/checklst.h>
#include <vector>
#include <wx/event.h>
#include <wx/string.h>

class Label;
class RadioGroup;
class ScalableButton;
class TextInput;
class wxBoxSizer;
class wxCommandEvent;

class wxStaticText;
class wxComboBox;
class wxStaticBitmap;

#define SAVE_PRESET_DIALOG_DEF_COLOUR wxColour(255, 255, 255)
#define SAVE_PRESET_DIALOG_INPUT_SIZE wxSize(FromDIP(360), FromDIP(28))
#define SAVE_PRESET_DIALOG_BUTTON_SIZE wxSize(FromDIP(60), FromDIP(24))

namespace Slic3r {
namespace GUI {

enum class PresetNameStatus { Valid, Warning, Invalid };

// ORCA Shared profile name validation for SavePresetDialog and PhysicalPrinterDialog.
PresetNameStatus check_preset_name(const PresetCollection &presets, const std::string &name, wxString &info_line);

// Where a preset saved under `name` goes when that is not the person's to choose: a preset that exists is
// saved where it is (true: inside the project), and the dialog locks its choice to that. nullopt for a new
// name, which can go either way.
std::optional<bool> locked_save_location(const PresetCollection &presets, const std::string &name);

class SavePresetDialog : public DPIDialog
{
public:
    // What happens to the selected physical printer when a printer preset is saved; the dialog
    // offers the first three, ChangePreset by default.
    enum ActionType
    {
        ChangePreset,
        AddPreset,
        Switch, 
        UndefAction
    };

    // Applies `action` to the selected physical printer for the printer preset saved as `preset_name`.
    // The dialog's OK passes the action chosen; a save made without the dialog passes ChangePreset.
    static void update_physical_printers(ActionType action, const std::string &preset_name);

private:
    class Item : public wxWindow
    {
    public:
        enum ValidationType
        {
            Valid,
            NoValid,
            Warning
        };

        Item(Preset::Type type, const std::string& suffix, wxBoxSizer* sizer, SavePresetDialog* parent);

        void            update_valid_bmp();
        virtual void DoSetSize(int x, int y, int width, int height, int sizeFlags = wxSIZE_AUTO);

        bool            is_valid()      const { return m_valid_type != NoValid; }
        Preset::Type    type()          const { return m_type; }
        std::string     preset_name()   const { return m_preset_name; }
        //BBS: add project embedded preset relate logic
        bool save_to_project() const { return m_save_to_project; }

        // Method to get detach state
        bool is_detached() const { return m_detach; }

        Preset::Type    m_type;
        ValidationType  m_valid_type;
        std::string		m_preset_name;

        SavePresetDialog*   m_parent        {nullptr};
        wxStaticBitmap*     m_valid_bmp     {nullptr};
        wxComboBox*         m_combo         {nullptr};
        TextInput*         m_input_ctrl    {nullptr};
        wxStaticText*       m_valid_label   {nullptr};

        PresetCollection*   m_presets       {nullptr};

        //BBS: add project embedded preset relate logic
        bool                m_save_to_project {false};
        RadioGroup*         m_radio_group; // ORCA
        bool                m_detach{false};
        bool                m_has_parent{false};
        std::set<std::string> m_kept_keys;
        Label*              m_keep_label    {nullptr}; // null for a preset without a parent, like the button
        ScalableButton*     m_keep_btn      {nullptr};
        std::vector<std::string> m_source_printers;
        Label*              m_source_label  {nullptr}; // only for a printer

        Button*             m_ok_btn        {nullptr};

        void update();
        void update_keep_label();
        void update_source_label();
        bool uses_all_printers() const;
        // A printer with a parent uses the parent's filaments and processes.
        bool picks_source_printers() const { return m_source_label != nullptr && (m_detach || !m_has_parent); }
    };

    std::vector<Item*>   m_items;

    wxBoxSizer*         m_presets_sizer     {nullptr};
    wxStaticText*       m_label             {nullptr};
    wxBoxSizer*         m_radio_sizer       {nullptr};  
    ActionType          m_action            {UndefAction};
    int                 m_mode;

    std::string         m_ph_printer_name;
    std::string         m_old_preset_name;

public:
    // mode is the settings mode; a caller that does not read get_detach_value() leaves it out, and detaching is not offered.
    SavePresetDialog(wxWindow* parent, Preset::Type type, int mode = -1, std::string suffix = "");
    SavePresetDialog(wxWindow* parent, std::vector<Preset::Type> types, int mode = -1, std::string suffix = "");
    ~SavePresetDialog();

    void AddItem(Preset::Type type, const std::string& suffix);

    std::string get_name();
    std::string get_name(Preset::Type type);
    void input_name_from_other(std::string new_preset_name);
    void confirm_from_other();

    bool enable_ok_btn() const;
    void add_info_for_edit_ph_printer(wxBoxSizer *sizer);
    void update_info_for_edit_ph_printer(const std::string &preset_name);
    void layout();
    //BBS: add project embedded preset relate logic
    bool get_save_to_project_selection(Preset::Type type);
    // Method to get the detach state
    bool get_detach_value(Preset::Type type);

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;
    void on_sys_color_changed() override {}

private:
    void build(std::vector<Preset::Type> types, std::string suffix = "");
    void on_select_cancel(wxCommandEvent &event);
    void accept(wxCommandEvent &event);
};

} // namespace GUI
} // namespace Slic3r

#endif
