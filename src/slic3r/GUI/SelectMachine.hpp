#ifndef slic3r_GUI_SelectMachine_hpp_
#define slic3r_GUI_SelectMachine_hpp_

#include <cstddef>
#include <string>
#include "libslic3r/PrintConfig.hpp"
#include <vector>
#include "libslic3r/ProjectTask.hpp"
#include <map>
#include <wx/image.h>
#include <wx/event.h>
#include <wx/dc.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <list>
#include <memory>
#include "libslic3r/Format/bbs_3mf.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/Jobs/PrintJob.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include "libslic3r/CommonDefs.hpp"
#include <wx/wx.h>
#include <wx/intl.h>
#include <wx/collpane.h>
#include <wx/dataview.h>
#include <wx/artprov.h>
#include <wx/xrc/xmlres.h>
#include <wx/gdicmn.h>
#include <wx/font.h>
#include <wx/colour.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/button.h>
#include <wx/dialog.h>
#include <wx/popupwin.h>
#include <wx/spinctrl.h>
#include <wx/wrapsizer.h>
#include <wx/srchctrl.h>

#include <unordered_map>

#include "boost/bimap/bimap.hpp"
#include "AmsMappingPopup.hpp"
#include "GUI_ObjectLayers.hpp"
#include "ReleaseNote.hpp"
#include "GUI_Utils.hpp"
#include "wxExtensions.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevNozzleSystem.h" // DevNozzle (get_mapped_nozzles return type)
#include "Plater.hpp"
#include "BBLStatusBar.hpp"
#include "BBLStatusBarPrint.hpp"
#include "PrePrintChecker.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/ScrolledWindow.hpp"
#include "Widgets/PopupWindow.hpp"
#include "Widgets/HyperLink.hpp" // ORCA
#include "DeviceTab/uiAMSBestPositionPopup.hpp"  // AMS best-position popup
#include "DeviceCore/DevFilaSwitch.h"            // Orca: DevFilaSwitch::SwitchPos for best-position helpers
#include <optional>
#include <wx/simplebook.h>
#include <wx/hashmap.h>

#include "Jobs/Worker.hpp"

#define  PRINT_OPT_BG_GRAY       0xF8F8F8
#define  PRINT_OPT_ITEM_BG_GRAY  0xD9D9D9


// Previous definitions
class LabeledCheckBox;
namespace Slic3r{
    class DevExtder;
}

namespace Slic3r { namespace GUI {

std::string get_nozzle_volume_type_cloud_string(NozzleVolumeType nozzle_volume_type);
void        print_ams_mapping_result(std::vector<FilamentInfo> &result);
wxString    get_shown_printer_name(const MachineObject* obj);
// enum PrintFromType moved to DeviceCore/DevDefs.h so shared device-mapping GUI
// headers can name it without an include cycle. SelectMachine.hpp still sees it via DeviceManager.hpp.

enum PrintPageMode {
    PrintPageModePrepare = 0,
    PrintPageModeSending,
    PrintPageModeFinish
};


class Material
{
public:
    int           id;
    MaterialItem *item;
};


enum class CloudTaskNozzleId : int
{
    NOZZLE_RIGHT    = 0,
    NOZZLE_LEFT     = 1,
};

enum class FilamentMapNozzleId : int
{
    NOZZLE_LEFT     = 1,
    NOZZLE_RIGHT    = 2,
};

enum class ConfigNozzleIdx : int
{
    NOZZLE_LEFT      = 0,
    NOZZLE_RIGHT     = 1,
};


// Orca: MaterialHash is keyed by material/extruder index and is iterated in key order in
// several places (e.g. the AMS override preview), so it must be an ordered container.
// std::unordered_map (what WX_DECLARE_HASH_MAP expands to under wxUSE_STD_CONTAINERS=1)
// iterates in an unspecified, implementation-dependent order, which scrambled that preview.
using MaterialHash = std::map<int, Material *>;

#define SELECT_MACHINE_DIALOG_BUTTON_SIZE wxSize(FromDIP(57), FromDIP(32))
#define SELECT_MACHINE_DIALOG_BUTTON_SIZE2 wxSize(FromDIP(80), FromDIP(32))
#define SELECT_MACHINE_DIALOG_SIMBOOK_SIZE wxSize(FromDIP(370), FromDIP(64))
#define SELECT_MACHINE_DIALOG_SIMBOOK_SIZE2 wxSize(FromDIP(670), FromDIP(32))
#define LIST_REFRESH_INTERVAL 200
static int get_brightness_value(wxImage image) {

    wxImage grayImage = image.ConvertToGreyscale();

    int width = grayImage.GetWidth();
    int height = grayImage.GetHeight();

    int totalLuminance = 0;
    unsigned char alpha;
    int num_none_transparent = 0;
    for (int y = 0; y < height; y += 2) {

        for (int x = 0; x < width; x += 2) {

            alpha = image.GetAlpha(x, y);
            if (alpha != 0) {
                wxColour pixelColor = grayImage.GetRed(x, y);
                totalLuminance += pixelColor.Red();
                num_none_transparent = num_none_transparent + 1;
            }
        }
    }
    if (totalLuminance <= 0 || num_none_transparent <= 0) {
        return 0;
    }
    return totalLuminance / num_none_transparent;
}

struct POItem
{
    std::string key;
    wxString    value; // the display value

 public:
    bool operator==(const POItem &other) const { return key == other.key && value == other.value; }
};

#define PRINT_OPT_WIDTH  FromDIP(72) // ORCA minimum segment width. Wider for longer labels
class PrintOptionItem : public wxPanel
{
public:
    PrintOptionItem(wxWindow* parent, std::vector<POItem> ops, std::string param = "");
    ~PrintOptionItem() {};

public:
    void        setValue(std::string value);
    std::string getValue() const { return selected_key; }
    void        update_options(std::vector<POItem> ops) {
        if (m_ops != ops)
        {
            m_ops = ops;
            selected_key = "";
            update_size();
            Refresh();
        }
    };

    bool is_enabled() const { return m_enable; }
    void enable(bool able) {
        if (m_enable != able)
        {
            m_enable = able;
            Refresh();
        }
    }

    void msw_rescale() { update_size(); Refresh(); };

    bool SetFont(const wxFont& font) override; // ORCA segment width follows the font

private:
    void update_size(); // ORCA segment width from the longest label
    void OnPaint(wxPaintEvent& event);
    void on_left_down(wxMouseEvent& evt);
    void doRender(wxDC& dc);

private:
    std::vector<POItem> m_ops;
    std::string selected_key;
    std::string m_param;
    int         m_opt_width{0}; // ORCA width of one segment

    bool m_enable = true;
};

class PrintOption : public wxPanel
{
private:
    std::string         m_param;
    std::vector<POItem> m_ops;
    Label              *m_printoption_title{nullptr};
    ScalableButton     *m_printoption_tips{ nullptr };
    PrintOptionItem    *m_printoption_item{nullptr};
    wxString           m_full_title;

public:
    PrintOption(wxWindow *parent, wxString title, wxString tips, std::vector<POItem> ops, std::string param = "");
    ~PrintOption(){};

public:
    void        enable(bool en);

    void        setValue(std::string value);
    std::string getValue();
    int         getValueInt();

    std::string getParam() const { return m_param; }

    bool        contain_opt(const std::string& opt_str) const;
    void        update_options(std::vector<POItem> ops, const wxString &tips);
    void        update_tooltip(const wxString &tips);
    void        update_title_display();
    void        insert_extra_widget(wxWindow* widget);

    void  msw_rescale();

    // override funcs
    bool  CanBeFocused() const override { return false; }

private:
    void OnPaint(wxPaintEvent &event);
    void render(wxDC &dc);
    void doRender(wxDC &dc);
};

class ThumbnailPanel : public wxPanel
{
public:
    wxBitmap        m_bitmap;
    wxStaticBitmap *m_staticbitmap{nullptr};

    ThumbnailPanel(wxWindow *parent, wxWindowID winid = wxID_ANY, const wxPoint &pos = wxDefaultPosition, const wxSize &size = wxDefaultSize);
    ~ThumbnailPanel();

    void OnPaint(wxPaintEvent &event);
    void PaintBackground(wxDC &dc);
    void OnEraseBackground(wxEraseEvent &event);
    void set_thumbnail(wxImage &img);
    void msw_rescale();
    void render(wxDC &dc);

private:
    ScalableBitmap m_background_bitmap;
    wxImage        m_image; // ORCA unscaled, to scale again on DPI change
    wxBitmap       bitmap_with_background;
    int            m_brightness_value{-1};
};


class SendModeSwitchButton : public wxPanel
{
public:
    SendModeSwitchButton(wxWindow *parent, wxString mode, bool sel);
    ~SendModeSwitchButton(){};

public:
    void msw_rescale();
    void setSelected(bool selected);
    bool isSelected(){return is_selected;};

private:
    void OnPaint(wxPaintEvent& event);
    void render(wxDC& dc);
    void on_left_down(wxMouseEvent& evt);
    void doRender(wxDC& dc);

private:
    bool is_selected {false};
    ScalableBitmap m_img_selected;
    ScalableBitmap m_img_unselected;
    ScalableBitmap m_img_selected_tag;
    ScalableBitmap m_img_unselected_tag;
};

class PrinterInfoBox;
class SelectMachineDialog : public DPIDialog
{
private:
    int                                 m_current_filament_id{0};
    int                                 m_print_plate_idx{0};
    int                                 m_print_plate_total{0};
    int                                 m_timeout_count{0};
    int                                 m_print_error_code{0};
    bool                                m_is_in_sending_mode{ false };
    bool                                m_flow_cali_locked{ false }; // Orca: Off and greyed out for a print whose filaments can't be calibrated automatically
    bool                                m_ams_mapping_res{ false };
    bool                                m_ams_mapping_valid{ false };
    bool                                m_export_3mf_cancel{ false };
    bool                                m_is_canceled{ false };
    bool                                m_is_rename_mode{ false };
    bool                                m_check_flag {false};
    bool                                m_pull_filament_pending{false};
    PrintPageMode                       m_print_page_mode{PrintPageMode::PrintPageModePrepare};
    std::string                         m_print_error_msg;
    std::string                         m_print_error_extra;
    std::string                         m_printer_last_select;
    std::string                         m_print_info;
    wxString                            m_current_project_name;
    PrintDialogStatus                   m_print_status { PrintStatusInit };
    wxColour                            m_colour_def_color{wxColour(255, 255, 255)};
    wxColour                            m_colour_bold_color{wxColour(38, 46, 48)};
    StateColor                          m_btn_bg_enable;

    std::unordered_map<std::string, PrintOption*> m_checkbox_list;
    std::list<PrintOption*>                  m_checkbox_list_order;

    std::shared_ptr<int>                m_token = std::make_shared<int>(0);
    wxString                             m_ams_tooltip;
    std::vector<wxString>               m_bedtype_list;
    std::vector<MachineObject*>         m_list;
    std::vector<FilamentInfo>           m_filaments;
    std::vector<FilamentInfo>           m_ams_mapping_result;
    std::unordered_map<int, int>        m_nozzle_mapping_result; // cached rack print-dispatch mapping: filament/group id -> physical nozzle pos
    std::vector<int>                    m_filaments_map;
    size_t                              m_display_nozzle_count{0};
    long                                m_manual_mapping_generation{0};
    // True once the user actually picked a different AMS/slot address for a used
    // filament. Automatic matching never sets it; auto re-mapping, a printer
    // switch and reopening the dialog clear it.
    bool                                m_filament_mapping_manually_changed{false};
    // Printer that manual selection belongs to, so a same-printer refresh can
    // keep it while a switch to another printer drops it.
    std::string                         m_filament_mapping_printer_id;
    std::shared_ptr<BBLStatusBarPrint>  m_status_bar;
    std::unique_ptr<Worker>             m_worker;

    Slic3r::DynamicPrintConfig          m_required_data_config;
    Slic3r::Model                       m_required_data_model;
    Slic3r::StoredPrintPlates           m_required_data_plate_data_list;
    std::string                         m_required_data_file_name;
    std::string                         m_required_data_file_path;

    // timelapse internal storage selection
    std::string                         m_timelapse_storage;   // "internal" or "external"; empty = unsupported
    ScalableButton*                     m_timelapse_folder_btn { nullptr };
    PopupWindow*                        m_timelapse_storage_popup { nullptr };
    // timelapse storage-low send-time gate (async ipcam MQTT round-trip)
    wxTimer*                            m_timelapse_check_timer { nullptr };
    int                                 m_timelapse_check_timeout_ms { 5000 };
    int                                 m_timelapse_check_elapsed_ms { 0 };
    int                                 m_timelapse_check_interval_ms { 100 };
    int                                 m_timelapse_total_layer { 0 };
    // Set while the print waits for an OPCP printer to delete its oldest timelapse videos.
    bool                                m_timelapse_waiting_delete { false };

    std::vector<POItem> ops_auto;
    std::vector<POItem> ops_no_auto;

protected:
    PrintFromType                       m_print_type{FROM_NORMAL};
    AmsMapingPopup                      m_mapping_popup{ nullptr };
    AmsMapingTipPopup                   m_mapping_tip_popup{ nullptr };
    AmsTutorialPopup                    m_mapping_tutorial_popup{ nullptr };
    MaterialHash                        m_materialList;
    Plater *                            m_plater{nullptr};
    wxPanel *                           m_options_other {nullptr};
    wxGridSizer*                        m_sizer_options{nullptr};
    wxBoxSizer*                         m_sizer_thumbnail{ nullptr };

    wxBoxSizer*                         m_basicl_sizer{ nullptr };
    wxBoxSizer*                         rename_sizer_v{ nullptr };
    wxBoxSizer*                         rename_sizer_h{ nullptr };
    wxBoxSizer*                         m_sizer_autorefill{ nullptr };
    wxBoxSizer*                         m_mapping_sugs_sizer{ nullptr };
    wxBoxSizer*                         m_change_filament_times_sizer{ nullptr };
    wxBoxSizer*                         m_warn_when_drying_sizer{ nullptr };
    Button*                             m_button_ensure{ nullptr };
    wxStaticBitmap *                    m_rename_button{nullptr};
    wxStaticBitmap*                     m_staticbitmap{ nullptr };
    wxStaticBitmap*                     m_bitmap_last_plate{ nullptr };
    wxStaticBitmap*                     m_bitmap_next_plate{ nullptr };
    wxStaticBitmap*                     img_amsmapping_tip{nullptr};
    ThumbnailPanel*                     m_thumbnailPanel{ nullptr };
    wxPanel*                            m_panel_status{ nullptr };
    wxPanel*                            m_basic_panel;
    wxPanel*                            m_rename_normal_panel{nullptr};
    wxPanel*                            m_panel_sending{nullptr};
    wxPanel*                            m_panel_prepare{nullptr};
    wxPanel*                            m_panel_finish{nullptr};

    wxScrolledWindow*                   m_scroll_area{nullptr};

    wxPanel*                            m_line_top{ nullptr };
    HyperLink*                          m_link_edit_nozzle{ nullptr };
    Label*                              m_st_txt_error_code{nullptr};
    Label*                              m_st_txt_error_desc{nullptr};
    Label*                              m_st_txt_extra_info{nullptr};
    Label*                              m_ams_backup_tip{nullptr};
    HyperLink*                          m_link_network_state{ nullptr }; // ORCA
    wxSimplebook*                       m_rename_switch_panel{nullptr};
    wxSimplebook*                       m_simplebook{nullptr};
    wxStaticText*                       m_rename_text{nullptr};
    Label*                              m_stext_time{ nullptr };
    Label*                              m_stext_weight{ nullptr };
    Label*                              m_saveTimeText{ nullptr }; // best-position "saves X" clickable tip
    PrinterMsgPanel *                   m_statictext_ams_msg{nullptr};
    Label*                              m_txt_change_filament_times{ nullptr };
    LabeledCheckBox*                    m_check_ext_change_assist{ nullptr };

    Label*                              m_txt_warn_when_drying{ nullptr };

    PrinterInfoBox*                     m_printer_box { nullptr};
    PrinterMsgPanel *                   m_text_printer_msg{nullptr};
    Label*                              m_text_printer_msg_tips{ nullptr };
    wxStaticText*                       m_staticText_bed_title{ nullptr };
    wxStaticText*                       m_stext_sending{ nullptr };
    wxStaticText*                       m_statictext_finish{nullptr};
    TextInput*                          m_rename_input{nullptr};
    wxTimer*                            m_refresh_timer{ nullptr };
    std::shared_ptr<PrintJob>           m_print_job;
    wxScrolledWindow*                   m_sw_print_failed_info{nullptr};
    ScalableBitmap *                    rename_editable{nullptr};
    ScalableBitmap *                    rename_editable_light{nullptr};
    wxStaticBitmap *                    timeimg{nullptr};
    ScalableBitmap *                    print_time{nullptr};
    wxStaticBitmap *                    weightimg{nullptr};
    ScalableBitmap *                    print_weight{nullptr};
    ScalableBitmap *                    ams_mapping_help_icon{nullptr};
    wxStaticBitmap *                    img_ams_backup{nullptr};
    ThumbnailData                       m_cur_input_thumbnail_data;
    ThumbnailData                       m_cur_no_light_thumbnail_data;
    ThumbnailData                       m_preview_thumbnail_data;//when ams map change
    std::vector<wxColour>               m_preview_colors_in_thumbnail;
    std::vector<wxColour>               m_cur_colors_in_thumbnail;
    std::vector<bool>                   m_edge_pixels;

    StaticBox*                          m_filament_panel;
    StaticBox*                          m_filament_left_panel;
    StaticBox*                          m_filament_right_panel;

    wxBoxSizer*                         m_filament_panel_sizer;
    wxBoxSizer*                         m_filament_panel_left_sizer;
    wxBoxSizer*                         m_filament_panel_right_sizer;
    wxBoxSizer*                         m_sizer_filament_2extruder;

    wxGridSizer*                        m_sizer_ams_mapping{ nullptr };
    wxGridSizer*                        m_sizer_ams_mapping_left{ nullptr };
    wxGridSizer*                        m_sizer_ams_mapping_right{ nullptr };

    PrePrintChecker                     m_pre_print_checker;
    ReselectMachineDialog*              m_best_pos_dialog{ nullptr }; // AMS best-position popup

public:
    static std::vector<wxString> MACHINE_BED_TYPE_STRING;
    static void                  init_machine_bed_types();
    static std::vector<std::string> MachineBedTypeString;

public:
    SelectMachineDialog(Plater *plater = nullptr);
    ~SelectMachineDialog();

    void init_bind();
    void init_timer();
    void show_print_failed_info(bool show, int code = 0, wxString description = wxEmptyString, wxString extra = wxEmptyString);
    void check_fcous_state(wxWindow* window);
    void popup_filament_backup();
    void update_select_layout(MachineObject *obj);
    void prepare_mode(bool refresh_button = true);
    void sending_mode();
    void finish_mode();
	void sync_ams_mapping_result(std::vector<FilamentInfo>& result);
    void prepare(int print_plate_idx);
    void show_status(PrintDialogStatus status, std::vector<wxString> params = std::vector<wxString>(), wxString wiki_url = wxEmptyString);
    void sys_color_changed();
    void reset_timeout();
    void update_user_printer();
    void reset_ams_material();
    void update_show_status(MachineObject* obj_ = nullptr);

    void UpdateStatusCheckWarning_ExtensionTool(MachineObject* obj_);

    void update_ams_check(MachineObject* obj);
    void update_filament_change_count();
    void on_rename_click(wxMouseEvent &event);
    void on_rename_enter();
    void update_printer_combobox(wxCommandEvent& event);
    void on_cancel(wxCloseEvent& event);
    void show_errors(wxString& info);
    void on_ok_btn(wxCommandEvent& event);
    void Enable_Auto_Refill(bool enable);
    void on_send_print();
    void clear_ip_address_config(wxCommandEvent& e);
    void on_refresh(wxCommandEvent& event);
    void on_set_finish_mapping(wxCommandEvent& evt);
    void on_print_job_cancel(wxCommandEvent& evt);
    void set_default();
    void change_materialitem_tip(bool no_ams_only_ext);
    void reset_and_sync_ams_list();
    void clone_thumbnail_data();
    void record_edge_pixels_data();
    wxColour adjust_color_for_render(const wxColour& color);
    void final_deal_edge_pixels_data(ThumbnailData& data);
    void updata_thumbnail_data_after_connected_printer();
    void unify_deal_thumbnail_data(ThumbnailData &input_data, ThumbnailData &no_light_data);
    void change_default_normal(int old_filament_id, wxColour temp_ams_color);
    void set_default_normal(const ThumbnailData&);
    void set_default_from_sdcard();
    void update_page_turn_state(bool show);
    void on_timer(wxTimerEvent& event);
    void on_selection_changed(wxCommandEvent &event);
    void Enable_Refresh_Button(bool en);
    void Enable_Send_Button(bool en);
    void on_dpi_changed(const wxRect& suggested_rect) override;
    void update_user_machine_list();
    void update_print_status_msg();
    void update_print_error_info(int code, std::string msg, std::string extra);
    bool has_timelapse_warning(wxString& msg);
    bool has_timelapse_warning() { wxString msg; return has_timelapse_warning(msg);};
    bool can_support_pa_auto_cali();
    wxString get_auto_flow_cali_prohibition(MachineObject* obj) const; // Orca: why flow calibration is locked Off, if it is
    bool is_same_printer_model();
    bool is_blocking_printing(MachineObject* obj_);
    bool is_nozzle_hrc_matched(const DevExtder* extruder, std::string& filament_type) const;
    bool check_sdcard_for_timelpase(MachineObject* obj);
    bool is_timeout();
    int  update_print_required_data(Slic3r::DynamicPrintConfig config, Slic3r::Model model, Slic3r::StoredPrintPlates plate_data_list, std::string file_name, std::string file_path);
    void set_print_type(PrintFromType type) {m_print_type = type;};
    bool Show(bool show) override;
    void show_init();
    bool do_ams_mapping(MachineObject *obj_,bool use_ams);
    // obj is the printer the dialog prints to; it decides how external spools are encoded.
    bool get_ams_mapping_result(const MachineObject* obj, std::string& mapping_array_str, std::string& mapping_array_str2, std::string& ams_mapping_info) const;
    bool build_nozzles_info(std::string& nozzles_info);
    void update_material_item_pos(MachineObject* obj_);
    const std::vector<int>& nozzle_display_map() const;
    // The device tool of each logical tool of the print being sent (device_tool_map).
    std::vector<int> print_device_tool_map() const;
    // The printer tool that prints the filament, -1 when it can't be determined.
    int manual_mapping_tool(const MachineObject* obj, int filament_id) const;
    bool validate_manual_mapping(MachineObject* obj, int filament_id, int tray_id, int ams_id, int slot_id) const;
    void advance_manual_mapping_generation();
    void auto_supply_with_ext(std::vector<DevAmsTray> slots);
    int  convert_filament_map_nozzle_id_to_task_nozzle_id(int nozzle_id) const;

    // Physical nozzle(s) a mapped filament (by filament index / FilamentInfo::id) prints on.
    // key: nozzle pos id, value: nozzle. Used by the per-nozzle filament blacklist check loop.
    std::map<int, DevNozzle> get_mapped_nozzles(int fila_id) const;

    // Short label of the physical nozzle(s) a filament prints on, shown on its send-dialog card:
    // rack slots ("R1", "R2 R3") for a nozzle-rack printer, or "L"/"R"/"L R" for a filament-switcher
    // printer. Empty for printers with neither (the card then shows no nozzle row).
    wxString get_mapped_nozzle_str(int fila_id) const;

    // Block Send while a rack printer is still reading its hotend information.
    bool CheckErrorRackStatus(MachineObject* obj_);
    // Warn (without blocking) when the rack inventory looks insufficient for the sliced plate:
    // fewer matching hotends than the plate needs, or matches relying on unreliable nozzle info.
    void CheckWarningRackStatus(MachineObject* obj_);
    // Compare the slicing file's nozzle requirements (validity, flow, diameter) against the
    // printer; the rack extruder is checked against its whole inventory (mounted + rack).
    bool CheckErrorExtruderNozzleWithSlicing(MachineObject* obj_);//return true if no errors
    // Direct-connected rack: the hotend each mapped slot feeds must match the slicing file. Returns true if no errors.
    bool CheckErrorSlotHotendWithSlicing(MachineObject* obj_);
    // Orca: a nozzle diameter differing from the one the printer remembers is a non-blocking
    // warning shown in the message board with an acknowledgement checkbox; Send stays disabled
    // until the user ticks it. m_nozzle_diameter_mismatch_msg is the current mismatch text (empty
    // when there is none), m_nozzle_diameter_ack_msg the text the user acknowledged; Send is
    // allowed only while the two match, so a changed or cleared mismatch re-requires acknowledgement.
    wxString m_nozzle_diameter_mismatch_msg;
    wxString m_nozzle_diameter_ack_msg;
    // Warn (without blocking) when a mapped filament would be printed from both extruders on a
    // dual-extruder printer, so per-nozzle manual K-value can't follow it across the whole print.
    bool CheckWarningFilamentCrossExtruder(MachineObject* obj_);
    // Recommends switching nozzle clumping detection to Auto when the file has stringing-prone
    // filament and the printer isn't in Auto.
    bool CheckWarningSmartNozzleBlobAuto(MachineObject* obj_);
    // H3C (hotend rack wired to an AMS 3H): warn when a mapped filament has to go into a hotend whose
    // inlet holds AMS 3H filament, which the printer cannot unload on its own. Returns false and
    // fills warning_msg when the warning applies.
    bool CheckWarningRackAmsNeedManualUnload(MachineObject* obj_, wxString& warning_msg);
    // H3C: warn when one hotend is mapped both AMS 3H and external AMS filament, which needs a manual
    // filament change because the AMS 3H cannot unload on its own.
    bool CheckWarningRackAmsMixExtAms(MachineObject* obj_, wxString& warning_msg);
    // H3C: warn when TPU is mapped to the hotend position the printer config marks as one where TPU
    // may slip out during a tool change (tpu_slip_on_toolchange_nozzle).
    bool CheckWarningTpuSlipOnToolChange(MachineObject* obj_, wxString& warning_msg);
    // H3C: warn when a high-temperature (chamber >= 40 C) print will use a hotend that still holds
    // low-temperature filament, which can clog it.
    bool CheckWarningHotendLowTempResidue(MachineObject* obj_, wxString& warning_msg);
    // AMS best-switch-position popup: suggests the filament arrangement that minimizes
    // filament-change time on filament-switcher printers; no-op for printers without a switcher.
    void on_reselect_dialog_btn_clicked(wxMouseEvent&);
    void update_best_pos_dialog(wxCommandEvent& evt);
    void refresh_save_time(MachineObject* obj);
    std::optional<float> get_filament_change_gap_time(MachineObject* obj_) const;
    std::map<int, DevFilaSwitch::SwitchPos> get_filament_suggest_pos(MachineObject* obj_) const;
    std::optional<DevFilaSwitch::SwitchPos> get_filament_suggest_pos(MachineObject* obj_, int fila_logic_id) const;
    bool is_at_suggested_pos(MachineObject* obj_, int fila_logic_id) const;
    wxString FormatTime(float totalSeconds);
    std::optional<FilamentInfo> get_mapped_filament_info(int fila_logic_id) const;
    bool is_used_filament(int fila_logic_id) const;

    // Rack print-dispatch nozzle mapping (H2C): request the printer's auto-mapping and consume the
    // result, gating the Send button while the printer computes. Both are no-ops for non-rack printers.
    bool CheckErrorSyncNozzleMappingResultV1(MachineObject* obj_);
    bool CheckErrorSyncNozzleMappingResultV0(MachineObject* obj_);
    void clear_nozzle_mapping();
    bool use_dynamic_nozzle_map() const;

    // Filament Track Switch: warn when the sliced switch state doesn't match the installed
    // hardware, and (for dynamic nozzle mapping) block Send when the switch is missing or not
    // set up. slicing_with_fila_switch() reports whether the file was sliced assuming a switch.
    bool slicing_with_fila_switch() const;
    bool CheckErrorDynamicSwitchNozzle(MachineObject* obj_);
    void on_flow_cali_option_changed();
    // PA-profile sharing (extrude_cali_manual_mode): device-side toggle shown only for pa_mode
    // printers when Flow Dynamics Calibration is off. See on_flow_cali_option_changed / send flow.
    void on_pa_value_option_changed();
    void update_pa_value_option(MachineObject *obj);

    bool is_ams_drying(MachineObject* obj);
    bool is_selected_ams_drying(MachineObject* obj);

    PrintFromType get_print_type() {return m_print_type;};
    wxString    format_steel_name(NozzleType type);
    PrintDialogStatus  get_status() { return m_print_status; }

private:
    void EnableEditing(bool enable);

    /* update scroll area size*/
    void update_scroll_area_size();

    /* update option area*/
    void update_option_opts(MachineObject *obj);
    void update_options_layout();

    /* timelapse storage-location selector */
    void update_timelapse_folder_btn_icon();
    void show_timelapse_folder_popup();
    void check_timelapse_storage_warning(MachineObject* obj);
    void start_timelapse_storage_check(MachineObject* obj);
    void on_timelapse_storage_check_timer(wxTimerEvent& event);
    void on_timelapse_storage_check_result();
    void ask_to_free_opcp_timelapse_storage(MachineObject* obj);
    void navigate_to_timelapse_page();

    // save and restore from config
    void load_option_vals(MachineObject* obj);
    void save_option_vals();
    void save_option_vals(MachineObject *obj);

    // enbale or disable external change assist
    bool is_enable_external_change_assist(std::vector<FilamentInfo>& ams_mapping_result);
    bool is_ext_change_assist() const; // ORCA checkbox shown and checked
};

class PrinterInfoBox : public StaticBox
{
public:
    PrinterInfoBox(wxWindow* parent, SelectMachineDialog* select_dialog);

public:
    void  UpdatePlate(const std::string& plate_name);

    ComboBox* GetPrinterComboBox() const { return m_comboBox_printer; }
    void      SetPrinterName(const wxString& printer_name) { m_comboBox_printer->SetValue(printer_name); };
    void      SetPrinters(const std::vector<MachineObject*>& sorted_printers);

    void  EnableEditing(bool enable);
    void  EnableRefreshButton(bool enable);

    void  SetDefault(bool from_sd);

    void  Rescale();

private:
    void  Create();

    void  OnBtnQuestionClicked(wxCommandEvent& event);

private:
    // owner
    SelectMachineDialog* m_select_dialog;

    Label*          m_stext_printer_title{ nullptr };
    ComboBox*       m_comboBox_printer{ nullptr };
    ScalableButton* m_button_refresh{ nullptr };
    ScalableButton* m_button_question { nullptr };

    wxStaticBitmap* m_bed_image{ nullptr };

    std::string              m_plate_name;    // ORCA to recreate the images on DPI change
    std::vector<std::string> m_printer_types;
};



wxDECLARE_EVENT(EVT_SWITCH_PRINT_OPTION, wxCommandEvent);

}} // namespace Slic3r::GUI

#endif
