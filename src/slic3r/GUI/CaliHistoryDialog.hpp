#ifndef slic3r_GUI_CaliHistory_hpp_
#define slic3r_GUI_CaliHistory_hpp_

#include "GUI_Utils.hpp"
#include "wxExtensions.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/SwitchButton.hpp"
#include "DeviceManager.hpp"
#include <vector>
#include "libslic3r/calib.hpp"
#include <wx/event.h>
#include <wx/timer.h>
#include <wx/panel.h>
#include "slic3r/GUI/DeviceErrorDialog.hpp"
#include <string>
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include <wx/arrstr.h>
#include <map>

namespace Slic3r {
namespace GUI {

class HistoryWindow : public DPIDialog {
public:
    HistoryWindow(wxWindow* parent, const std::vector<PACalibResult>& calib_results_history, bool& show);
    ~HistoryWindow();
    void on_dpi_changed(const wxRect& suggested_rect) {}
    void on_select_nozzle(wxCommandEvent& evt);
    void on_switch_extruder(wxCommandEvent &evt);
    void on_pick_tool(wxCommandEvent &evt);
    void reqeust_history_result(MachineObject* obj);
    void sync_history_result(MachineObject* obj);
    void on_device_connected(MachineObject* obj);
    void on_timer(wxTimerEvent& event);
    void update(MachineObject* obj);
protected:
    void sync_history_data();
    void fit_to_table();
    void enbale_action_buttons(bool enable);
    float get_nozzle_value();
    int get_extruder_id();
    // Whether the window picks one of more than two tools, instead of a left or right nozzle.
    bool picks_tool() const { return m_tool_picker && m_tool_picker->GetCount() > 0; }
    bool support_nozzle_id_column();

    void on_click_new_button(wxCommandEvent &event);

    wxPanel*                   m_history_data_panel;
    ComboBox*                  m_comboBox_nozzle_dia;
    SwitchButton*              m_extruder_switch_btn;
    // One button per tool on a printer with more than two tools, named as the Device tab names them.
    MultiSwitchButton*         m_tool_picker{ nullptr };
    Label*              m_tips;

    wxTimer*                   m_refresh_timer { nullptr };

    bool&                      m_show_history_dialog;
    std::vector<PACalibResult> m_calib_results_history;
    MachineObject*             curr_obj { nullptr };

    bool                       m_ui_op_lock{ false };
};

class EditCalibrationHistoryDialog : public DPIDialog
{
public:
    EditCalibrationHistoryDialog(wxWindow *parent, const PACalibResult &result, const MachineObject *obj, const std::vector<PACalibResult> history_results);
    ~EditCalibrationHistoryDialog();
    void on_dpi_changed(const wxRect& suggested_rect) override;
    PACalibResult get_result();

protected:
    virtual void on_save(wxCommandEvent& event);
    virtual void on_cancel(wxCommandEvent& event);

protected:
    std::string m_old_name;
    PACalibResult m_new_result;
    std::vector<PACalibResult> m_history_results;
    const MachineObject * curr_obj;

    TextInput* m_name_value{ nullptr };
    TextInput* m_k_value{ nullptr };
};

class NewCalibrationHistoryDialog : public DPIDialog
{
public:
    NewCalibrationHistoryDialog(wxWindow *parent, const std::vector<PACalibResult> history_results);
    ~NewCalibrationHistoryDialog(){};
    void on_dpi_changed(const wxRect &suggested_rect) override{};

protected:
    virtual void on_ok(wxCommandEvent &event);
    virtual void on_cancel(wxCommandEvent &event);
    void on_select_nozzle_pos(wxCommandEvent &event);
    void on_select_tool(wxCommandEvent &event);


    wxArrayString get_all_filaments(const MachineObject *obj);
    // extruder_index 0 : left, 1 : right; with more than two tools the index of the tool picker's entry
    int get_extruder_id(int extruder_index);
    int get_nozzle_combo_id_code() const;      // rack hotend position code, -1 if none

    // One present slot an OPCP printer offers for a manual entry, with the pair the printer files
    // the entry under and the tool the slot feeds.
    struct SlotChoice
    {
        int         ams_id;
        int         slot_id;
        int         tray_id;
        int         tool;
        std::string filament_id;
    };
    void build_slot_choices();
    // Picks the slot matching the chosen filament on the selected tool, else the tool's first.
    void update_default_slot();

protected:
    PACalibResult m_new_result;
    std::vector<PACalibResult> m_history_results;
    MachineObject *  curr_obj{nullptr};
    std::vector<SlotChoice> m_slot_choices;

    TextInput *m_name_value{nullptr};
    TextInput *m_k_value{nullptr};

    ComboBox *m_comboBox_nozzle_diameter{nullptr};
    ComboBox *m_comboBox_filament{nullptr};
    ComboBox *m_comboBox_extruder{nullptr};
    ComboBox *m_comboBox_slot{nullptr};
    ComboBox *m_comboBox_nozzle_type{nullptr};
    ComboBox *m_comboBox_nozzle_id{nullptr};

    struct FilamentInfos
    {
        std::string filament_id;
        std::string setting_id;
    };
    std::map<std::string, FilamentInfos> map_filament_items;
};

} // namespace GUI
} // namespace Slic3r

#endif
