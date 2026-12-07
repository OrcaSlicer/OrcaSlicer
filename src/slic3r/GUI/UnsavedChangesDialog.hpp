#ifndef slic3r_UnsavedChangesDialog_hpp_
#define slic3r_UnsavedChangesDialog_hpp_

#include "slic3r/GUI/Event.hpp"
#include <memory>
#include "libslic3r/Preset.hpp"
#include <string>
#include <utility>
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <array>
#include <cstddef>
#include <wx/dataview.h>
#include <climits>
#include <map>
#include <tuple>
#include <vector>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/variant.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/scrolwin.h>

#include "GUI_Utils.hpp"
#include "wxExtensions.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/ProcessSettingsMerger.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/LabeledCheckBox.hpp"
#include "Widgets/ScrolledWindow.hpp"
#include "Lazy.hpp"

class ScalableButton;
class wxStaticText;
class CheckBox;

namespace Slic3r {
namespace GUI{

wxDECLARE_EVENT(EVT_DIFF_DIALOG_TRANSFER, SimpleEvent);

// ----------------------------------------------------------------------------
//                  ModelNode: a node inside DiffModel
// ----------------------------------------------------------------------------

class ModelNode;
class PresetComboBox;
class MainFrame;
using ModelNodePtrArray = std::vector<std::unique_ptr<ModelNode>>;

// On all of 3 different platforms Bitmap+Text icon column looks different
// because of Markup text is missed or not implemented.
// As a temporary workaround, we will use:
// MSW - DataViewBitmapText (our custom renderer wxBitmap + wxString, supported Markup text)
// OSX - -//-, but Markup text is not implemented right now
// GTK - wxDataViewIconText (wxWidgets for GTK renderer wxIcon + wxString, supported Markup text)
class ModelNode
{
    wxWindow*           m_parent_win{ nullptr };

    ModelNode*          m_parent;
    ModelNodePtrArray   m_children;
    wxBitmap            m_empty_bmp;
    Preset::Type        m_preset_type {Preset::TYPE_INVALID};

    std::string         m_icon_name;
    std::string         m_group_id;
    // saved values for colors if they exist
    wxString            m_old_color;
    wxString            m_new_color;

#ifdef __linux__
    wxIcon              get_bitmap(const wxString& color);
#else
    wxBitmap            get_bitmap(const wxString& color);
#endif //__linux__

public:

    bool        m_toggle {true};
#ifdef __linux__
    wxIcon      m_icon;
    wxIcon      m_old_color_bmp;
    wxIcon      m_new_color_bmp;
#else
    wxBitmap    m_icon;
    wxBitmap    m_old_color_bmp;
    wxBitmap    m_new_color_bmp;
#endif //__linux__
    wxString    m_text;
    wxString    m_match_text;
    wxString    m_old_value;
    wxString    m_new_value;

    // TODO/FIXME:
    // the GTK version of wxDVC (in particular wxDataViewCtrlInternal::ItemAdded)
    // needs to know in advance if a node is or _will be_ a container.
    // Thus implementing:
    //   bool IsContainer() const
    //    { return m_children.size()>0; }
    // doesn't work with wxGTK when DiffModel::AddToClassical is called
    // AND the classical node was removed (a new node temporary without children
    // would be added to the control)
    bool                m_container {true};

    // preset(root) node
    ModelNode(Preset::Type preset_type, wxWindow* parent_win, const wxString& text, const std::string& icon_name,
              const std::string& group_id = "", bool toggle = true, const wxString& match_text = wxEmptyString);

    // category node
    ModelNode(ModelNode* parent, const wxString& text, const std::string& icon_name, const wxString& match_text = wxEmptyString);

    // group node
    ModelNode(ModelNode* parent, const wxString& text, const wxString& match_text = wxEmptyString);

    // option node
    ModelNode(ModelNode* parent, const wxString& text, const wxString& old_value, const wxString& new_value,
              const wxString& match_text = wxEmptyString);

    bool                IsContainer() const         { return m_container; }
    bool                IsToggled() const           { return m_toggle; }
    void                Toggle(bool toggle = true)  { m_toggle = toggle; }
    bool                IsRoot() const              { return m_parent == nullptr; }
    Preset::Type        type() const                { return m_preset_type; }
    const wxString&     text() const                { return m_text; }
    const wxString&     match_text() const          { return m_match_text; }
    const std::string&  group_id() const            { return m_group_id; }

    ModelNode*          GetParent()                 { return m_parent; }
    ModelNodePtrArray&  GetChildren()               { return m_children; }
    ModelNode*          GetNthChild(unsigned int n) { return m_children[n].get(); }
    unsigned int        GetChildCount() const       { return (unsigned int)(m_children.size()); }

    void Append(std::unique_ptr<ModelNode> child)   { m_children.emplace_back(std::move(child)); }

    void UpdateEnabling();
    void UpdateIcons();
};


// ----------------------------------------------------------------------------
//                  DiffModel
// ----------------------------------------------------------------------------

class DiffModel : public wxDataViewModel
{
    wxWindow*               m_parent_win { nullptr };
    ModelNodePtrArray       m_preset_nodes;

    wxDataViewCtrl*         m_ctrl{ nullptr };

    ModelNode *AddOption(ModelNode *group_node,
                         wxString   option_name,
                         wxString   old_value,
                         wxString   new_value,
                         const wxString& match_name = wxEmptyString);
    ModelNode *AddOptionWithGroup(ModelNode *category_node,
                                  wxString   group_name,
                                  wxString   option_name,
                                  wxString   old_value,
                                  wxString   new_value,
                                  const wxString& raw_group_name = wxEmptyString,
                                  const wxString& raw_option_name = wxEmptyString);
    ModelNode *AddOptionWithGroupAndCategory(ModelNode *preset_node,
                                             wxString   category_name,
                                             wxString   group_name,
                                             wxString   option_name,
                                             wxString   old_value,
                                             wxString   new_value,
                                             const std::string category_icon_name,
                                             const wxString& raw_category_name = wxEmptyString,
                                             const wxString& raw_group_name = wxEmptyString,
                                             const wxString& raw_option_name = wxEmptyString);

public:
    enum {
        colToggle,
        colIconText,
        colOldValue,
        colNewValue,
        colMax
    };

    DiffModel(wxWindow* parent);
    ~DiffModel() override = default;

    void            SetAssociatedControl(wxDataViewCtrl* ctrl) { m_ctrl = ctrl; }

    wxDataViewItem  AddPreset(Preset::Type type, wxString preset_name, PrinterTechnology pt, const std::string& group_id = "", bool toggle = true);
    wxDataViewItem  AddOption(Preset::Type type, wxString category_name, wxString group_name, wxString option_name,
                              wxString old_value, wxString new_value, const std::string category_icon_name, const std::string& group_id = "");

    void            UpdateItemEnabling(wxDataViewItem item);
    bool            IsEnabledItem(const wxDataViewItem& item);

    unsigned int    GetColumnCount() const override { return colMax; }
    wxString        GetColumnType(unsigned int col) const override;
    void            Rescale();

    wxDataViewItem  Delete(const wxDataViewItem& item);
    void            Clear();

    wxDataViewItem  GetParent(const wxDataViewItem& item) const override;
    unsigned int    GetChildren(const wxDataViewItem& parent, wxDataViewItemArray& array) const override;

    void GetValue(wxVariant& variant, const wxDataViewItem& item, unsigned int col) const override;
    bool SetValue(const wxVariant& variant, const wxDataViewItem& item, unsigned int col) override;

    bool IsEnabled(const wxDataViewItem& item, unsigned int col) const override;
    bool IsContainer(const wxDataViewItem& item) const override;
    // Is the container just a header or an item with all columns
    // In our case it is an item with all columns
    bool HasContainerColumns(const wxDataViewItem& WXUNUSED(item)) const override { return true; }
};


// ----------------------------------------------------------------------------
//                  DiffViewCtrl
// ----------------------------------------------------------------------------

class DiffViewCtrl : public wxDataViewCtrl
{
    bool                    m_has_long_strings{ false };
    bool                    m_empty_selection { false };
    int                     m_em_unit;

    struct ItemData
    {
        std::string     opt_key;
        wxString        opt_name;
        wxString        old_val;
        wxString        new_val;
        Preset::Type    type;
        std::string     group_id;
        bool            is_long{ false };
    };

    // tree items related to the options
    std::map<wxDataViewItem, ItemData> m_items_map;
    std::map<unsigned int, int>        m_columns_width;

public:
    DiffViewCtrl(wxWindow* parent, wxSize size);
    ~DiffViewCtrl();

    DiffModel* model{ nullptr };

    void    AppendBmpTextColumn(const wxString& label, unsigned model_column, int width, bool set_expander = false);
    void    AppendToggleColumn_(const wxString& label, unsigned model_column, int width);
    void    Rescale(int em = 0);
    void    Append(const std::string& opt_key, Preset::Type type, wxString category_name, wxString group_name, wxString option_name,
                   wxString old_value, wxString new_value, const std::string category_icon_name, const std::string& group_id = "");
    void    Clear();

    wxString    get_short_string(wxString full_string);
    bool        has_selection() { return !m_empty_selection; }
    void        context_menu(wxDataViewEvent& event);
    void        item_value_changed(wxDataViewEvent& event);
    void        set_em_unit(int em) { m_em_unit = em; }
    bool        has_unselected_options();

    std::vector<std::string> options(Preset::Type type, bool selected);
    std::vector<std::string> options(Preset::Type type, const std::string& group_id, bool selected);
    std::vector<std::string> selected_options();
};

// Discard and Cancel buttons are always but next buttons are optional
enum ActionButtons {
    TRANSFER = 1,
    KEEP = 2,
    SAVE = 4,
    DONT_SAVE = 8,
    REMEMBER_CHOISE = 0x10000
};

enum class Action {
    Undef,
    Transfer,
    Discard,
    Save
};

//------------------------------------------
//          UnsavedChangesDialog
//------------------------------------------
#define BOTH_SIDES_BORDER 25

struct PresetItem
{
    Preset::Type type;
    std::string  opt_key;
    wxString     category_name;
    wxString     group_name;
    wxString     option_name;
    wxString     old_value;
    wxString     new_value;
    int          order{ INT_MAX };  // position on the settings pages; rows on no page sort last
    int          extruder_id{ 0 };  // extruder of a per-extruder page row, else 0
    bool         has_icon{ false }; // a value is too long to show, so the row has a compare button
};


class UnsavedChangesDialog : public DPIDialog
{
protected:
    wxPanel *     m_top_line;
    wxPanel *     m_panel_tab;
    wxPanel *     m_table_top;
    wxStaticText *static_temp_title;
    wxStaticText *static_oldv_title { nullptr };
    wxStaticText *static_newv_title { nullptr };
    wxBoxSizer *  m_sizer_bottom;
    int           m_value_width { 0 };

    //DiffViewCtrl*           m_tree          { nullptr };
    Button*                 m_save_btn      { nullptr };
    Button*                 m_transfer_btn  { nullptr };
    Button*                 m_discard_btn   { nullptr };
    Button*                 m_cancel_btn    { nullptr };
    wxStaticText*           m_action_line   { nullptr };
    wxStaticText*           m_info_line     { nullptr };
    wxScrolledWindow*       m_scrolledWindow{ nullptr };

    int                     m_first_value_width { 0 };
    int                     m_content_width     { 0 };

    bool                    m_has_long_strings  { false };
    int                     m_save_btn_id       { wxID_ANY };
    int                     m_move_btn_id       { wxID_ANY };
    int                     m_continue_btn_id   { wxID_ANY };

    std::string             m_app_config_key;

    static constexpr char ActTransfer[] = "transfer";
    static constexpr char ActDiscard[]  = "discard";
    static constexpr char ActSave[]     = "save";

    // selected action after Dialog closing
    Action m_exit_action {Action::Undef};

public:
    //BBS: add project embedded preset relate logic
    struct PresetData
    {
        std::string name;
        Preset::Type type;
        bool save_to_project;

        PresetData(std::string preset_name, Preset::Type preset_type, bool save_project)
            :name(preset_name), type(preset_type), save_to_project(save_project)
        {
        }
    };
public:
    int getUpdateItemCount() { return m_presetitems.size(); }  

private:
    std::vector<PresetItem> m_presetitems;
    std::vector<std::tuple<::CheckBox *, std::string, int, int>> m_sync_checks; // checkbox, option, value position and column of each copy
    std::vector<std::tuple<::CheckBox *, Preset::Type, std::string>> m_option_checks; // checkbox, preset type and option of each change
    std::vector<std::pair<::CheckBox *, std::vector<::CheckBox *>>> m_all_checks; // a box ticking several changes or copies, and those
    std::vector<std::vector<wxWindow *>> m_sync_columns; // the label column, then one per extruder; the header window first
    size_t add_all_check(wxWindow *parent);
    void   update_all_checks();
    // The options of the changed rows of the type (any type for nullptr) whose box is ticked, or not. A row without
    // a box is always selected.
    std::vector<std::string> options_by_selection(const Preset::Type *type, bool selected) const;
    // preset names which are modified in SavePresetDialog and related types
    std::vector<PresetData>  names_and_types;
    //std::vector<std::pair<std::string, Preset::Type>>  names_and_types;
    // additional action buttons used in dialog
    int m_buttons { ActionButtons::TRANSFER | ActionButtons::SAVE };
    // Set only by the preset-switch constructor; used to re-check a remembered Save choice.
    PresetCollection* m_dependent_presets { nullptr };

    std::string m_new_selected_preset_name;

    // The config PresetBundle::save_changes_for_preset writes for this collection's edited preset:
    // the edited values with the unselected options reverted to the selected preset's values.
    DynamicPrintConfig make_save_config(PresetCollection& presets);
    // True when the presets this Save action would write contain a reportable unresolved plugin
    // value. Checks the same configs as save(), without showing a dialog.
    bool selected_save_needs_plugin_warning();

public:

    struct SyncExtruderParams
    {
        // Where an option's values are in each column, -1 for a column without one, and how many each holds.
        struct Positions
        {
            int              stride;
            std::vector<int> index;
        };
        DynamicConfig                    *config;    // the options to copy, with their values before the copy
        std::vector<wxString>             titles;    // the source and targets, in extruder (or nozzle variant) order
        int                               source;    // the source's column
        std::map<std::string, Positions>  positions; // per option
    };

    // show unsaved changes when preset is switching
    UnsavedChangesDialog(Preset::Type type, PresetCollection* dependent_presets, const std::string& new_selected_preset, bool no_transfer = false);
    // show unsaved changes for all another cases
    UnsavedChangesDialog(const wxString& caption, const wxString& header, const std::string& app_config_key, int act_buttons);
    UnsavedChangesDialog(const wxString &caption, const wxString &header, Preset::Type type, SyncExtruderParams params);
    ~UnsavedChangesDialog() override = default;

    int ShowModal() override;

    void        build(Preset::Type type, PresetCollection *dependent_presets, const std::string &new_selected_preset, const wxString &header = "");
    void update(Preset::Type type, PresetCollection* dependent_presets, const std::string& new_selected_preset, const wxString& header);
    void update_list(SyncExtruderParams *params = nullptr);
    bool value_clips(const wxString &value) const;
    void        update_tree(Preset::Type type, PresetCollection *presets);
    void        update_tree(Preset::Type type, DynamicConfig *config);
    void show_info_line(Action action, std::string preset_name = "");
    void update_config(Action action);
    void close(Action action);
    // save information about saved presets and their types to names_and_types and show SavePresetDialog to set the names for new presets
    bool save(PresetCollection* dependent_presets, bool show_save_preset_dialog = true);

    // Option and variant column of each ticked copy in the extruder sync dialog.
    std::vector<std::pair<std::string, int>> get_sync_selection() const;

    bool save_preset() const        { return m_exit_action == Action::Save;     }
    bool transfer_changes() const   { return m_exit_action == Action::Transfer; }
    bool discard() const            { return m_exit_action == Action::Discard;  }

    // get full bundle of preset names and types for saving
    //BBS: add project embedded preset relate logic
    const std::vector<UnsavedChangesDialog::PresetData>& get_names_and_types() { return names_and_types; }
    bool get_save_to_project_option() { return names_and_types[0].save_to_project; }
    //const std::vector<std::pair<std::string, Preset::Type>>& get_names_and_types() { return names_and_types; }
    // short version of the previous function, for the case, when just one preset is modified
    std::string get_preset_name() { return names_and_types[0].name; }

    std::vector<std::string> get_unselected_options(Preset::Type type)  { return options_by_selection(&type, false); }
    std::vector<std::string> get_selected_options  (Preset::Type type)  { return options_by_selection(&type, true); }
    std::vector<std::string> get_selected_options()                     { return options_by_selection(nullptr, true); }
    bool                     has_unselected_options()                   { return !options_by_selection(nullptr, false).empty(); }

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;
    void on_sys_color_changed() override;
    bool check_option_valid();
};


//------------------------------------------
//          FullCompareDialog
//------------------------------------------
class FullCompareDialog : public wxDialog
{
public:
    FullCompareDialog(const wxString& option_name, const wxString& old_value, const wxString& new_value,
                      const wxString& old_value_header, const wxString& new_value_header);
    ~FullCompareDialog() override = default;
};


//------------------------------------------
//          DiffPresetDialog
//------------------------------------------
class DiffPresetDialog : public DPIDialog, public LazyInstance<DiffPresetDialog>
{
    DiffViewCtrl*           m_tree              { nullptr };
    wxBoxSizer*             m_presets_sizer     { nullptr };
    wxBoxSizer*             m_transfer_details_sizer { nullptr };
    wxStaticText*           m_top_info_line     { nullptr };
    wxStaticText*           m_bottom_info_line  { nullptr };
    wxStaticText*           m_nozzle_transfer_warning { nullptr };
    wxStaticText*           m_transfer_project_file { nullptr };
    wxStaticText*           m_transfer_unsaved_legend { nullptr };
    LabeledCheckBox*        m_show_all_presets  { nullptr };
    LabeledCheckBox*        m_use_for_transfer  { nullptr };
    wxBoxSizer*             m_buttons           { nullptr };
    wxBoxSizer*             m_edit_sizer        { nullptr };

    Preset::Type            m_view_type         { Preset::TYPE_INVALID };
    PrinterTechnology       m_pr_technology;
    std::unique_ptr<PresetBundle>   m_preset_bundle_left;
    std::unique_ptr<PresetBundle>   m_preset_bundle_right;
    bool                    m_process_transfer_mode { false };
    bool                    m_no_transfer_variant { false };
    Button*                 m_save_process_btn { nullptr };
    DynamicPrintConfig      m_transfer_saved_config;
    DynamicPrintConfig      m_transfer_edited_config;
    DynamicPrintConfig      m_transfer_parent_config;
    bool                    m_has_transfer_parent_config { false };
    std::string             m_transfer_source_profile_name;
    std::string             m_transfer_initial_target_profile_name;
    wxString                m_transfer_project_file_name;

    struct DiffPresets;

    void create_buttons();
    void create_edit_sizer();
    void complete_dialog_creation();
    void create_presets_sizer();
    void create_transfer_details_sizer();
    void create_info_lines();
    void create_tree();
    void create_show_all_presets_chb();

    void update_bottom_info(wxString bottom_info = "");
    void update_tree();
    void update_transfer_tree();
    void update_transfer_details();
    void update_bundles_from_app();
    void update_controls_visibility(Preset::Type type = Preset::TYPE_INVALID);
    void update_compatibility(const std::string& preset_name, Preset::Type type, PresetBundle* preset_bundle);
    DiffPresets* find_preset_combo(Preset::Type type);
         
    void button_event(Action act);

    struct DiffPresets
    {
        PresetComboBox* presets_left    { nullptr };
        ScalableButton* equal_bmp       { nullptr };
        wxStaticText*   transfer_arrow  { nullptr };
        PresetComboBox* presets_right   { nullptr };
    };

    struct TransferIdentityControls
    {
        Preset::Type  type { Preset::TYPE_INVALID };
        wxStaticText* source { nullptr };
        wxStaticText* relation { nullptr };
        wxStaticText* target { nullptr };
    };

    std::vector<DiffPresets> m_preset_combos;
    std::vector<TransferIdentityControls> m_transfer_identity_controls;

public:
    DiffPresetDialog(MainFrame*mainframe);
    ~DiffPresetDialog() override = default;

    void show(Preset::Type type = Preset::TYPE_INVALID);
    int  show_process_transfer(const PresetBundle& target_bundle,
                               const std::string& source_profile_name,
                               const std::string& initial_target_profile,
                               const DynamicPrintConfig& saved_config,
                               const DynamicPrintConfig& edited_config,
                               const DynamicPrintConfig* parent_config,
                               const wxString& project_file_name, bool no_transfer_variant);
    void update_presets(Preset::Type type = Preset::TYPE_INVALID);

    Preset::Type        view_type() const           { return m_view_type; }
    PrinterTechnology   printer_technology() const  { return m_pr_technology; }

    std::string get_left_preset_name(Preset::Type type);
    std::string get_right_preset_name(Preset::Type type);

    std::vector<std::string> get_selected_options(Preset::Type type) const { return m_tree->options(type, true); }
    ProcessSettingsMerger::TransferSelection selected_transfer_options() const;
    std::string selected_transfer_source_profile_name() const;
    std::string selected_transfer_target_profile_name() const;

    std::array<Preset::Type, 3>         types_list() const;

    void on_dpi_changed(const wxRect& suggested_rect) override;
    void on_sys_color_changed() override;
};

}
}

#endif //slic3r_UnsavedChangesDialog_hpp_
