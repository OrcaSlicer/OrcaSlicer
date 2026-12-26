#ifndef slic3r_SavePresetDialog_hpp_
#define slic3r_SavePresetDialog_hpp_

//#include <wx/gdicmn.h>

#include "libslic3r/Preset.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "GUI_Utils.hpp"
#include <optional>
#include <string>
#include <wx/anybutton.h>
#include <wx/sizer.h>
#include <wx/checklst.h>
#include <vector>
#include <wx/event.h>
#include <wx/string.h>

class RadioGroup;
class LabeledCheckBox;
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

// Validation of a new name for the selected preset: the rules of check_preset_name(), except that the name of
// another existing preset is refused instead of offered for overwriting, and the current name is not a change.
PresetNameStatus check_preset_rename(const PresetCollection &presets, const std::string &name, wxString &info_line);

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
        // The new name is for the selected user preset itself, not for a copy of it.
        bool is_renaming() const { return m_rename; }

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
        RadioGroup*         m_radio_group   {nullptr}; // ORCA
        bool                m_detach{false};
        LabeledCheckBox*    m_detach_check  {nullptr};
        bool                m_rename{false};

        Button*             m_ok_btn        {nullptr};

        void update();
    };

    std::vector<Item*>   m_items;

    wxBoxSizer*         m_presets_sizer     {nullptr};
    wxStaticText*       m_label             {nullptr};
    wxBoxSizer*         m_radio_sizer       {nullptr};  
    ActionType          m_action            {UndefAction};
    int                 m_mode;
    bool                m_offer_rename      {false};

    std::string         m_ph_printer_name;
    std::string         m_old_preset_name;

public:
    // `offer_rename` adds a "Rename existing preset" choice when the selected preset is a user preset.
    SavePresetDialog(wxWindow* parent, Preset::Type type, int mode = 0, std::string suffix = "", bool offer_rename = false);
    SavePresetDialog(wxWindow* parent, std::vector<Preset::Type> types, int mode = 0, std::string suffix = "");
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
    // Whether "Rename existing preset" was chosen for the preset of `type`.
    bool get_rename_value(Preset::Type type);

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
