#ifndef slic3r_StatusPanel_hpp_
#define slic3r_StatusPanel_hpp_

#include <vector>
#include <cstdint>

#include "libslic3r/ProjectTask.hpp"
#include "DeviceManager.hpp"
#include "MonitorPage.hpp"
#include "SliceInfoPanel.hpp"
#include "CameraPopup.hpp"
#include "GUI.hpp"
#include "ThermalPreconditioningDialog.hpp"
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <string>
#include <vector>
#include <set>
#include <utility>
#include <functional>
#include "slic3r/GUI/wxExtensions.hpp"
#include <wx/event.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <ctime>
#include "slic3r/GUI/GUI_Utils.hpp"
#include <unordered_map>
#include <unordered_set>
#include "slic3r/GUI/wxMediaCtrl3.h"
#include "slic3r/GUI/Widgets/StaticBox.hpp"
#include <nlohmann/json.hpp>
#include <boost/date_time/posix_time/ptime.hpp>
#include <map>
#include <wx/string.h>
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "libslic3r/calib.hpp"
#include "slic3r/GUI/Event.hpp"
#include <optional>
#include <wx/panel.h>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/scrolwin.h>
#include <wx/simplebook.h>
#include <wx/toplevel.h>
#include <wx/sizer.h>
#include <wx/gbsizer.h>
#include <wx/string.h>
#include <wx/webrequest.h>
#include <wx/weakref.h>
#include <chrono>
#include <memory>
#include <wx/webview.h>
#include <wx/dialog.h>
#include <wx/weakref.h>
#include "MediaPlayCtrl.h"
#include "WebMediaController.hpp"
#include "AMSSetting.hpp"
#include "Calibration.hpp"
#include "CalibrationRegistry.hpp"
#include "CalibrationWizardPage.hpp"
#include <wx/dialog.h>
#include <wx/weakref.h>
#include "PrintOptionsDialog.hpp"
#include "SafetyOptionsDialog.hpp"
#include "AMSMaterialsSetting.hpp"
#include "ReleaseNote.hpp"
#include "Widgets/SwitchButton.hpp"
#include "Widgets/AxisCtrlButton.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/TempInput.hpp"
#include "Widgets/StaticLine.hpp"
#include "Widgets/ProgressBar.hpp"
#include "Widgets/ImageSwitchButton.hpp"
#include "Widgets/AMSControl.hpp"
#include "Widgets/FilamentLoad.hpp"
#include "Widgets/FanControl.hpp"
#include "HMS.hpp"
#include "PartSkipDialog.hpp"
#include "DeviceErrorDialog.hpp"
#include "StagedBuild.hpp"

class StepIndicator;
class wxChoice;
class ComboBox;

#define COMMAND_TIMEOUT         5

namespace Slic3r {

class DevExtderSystem;

namespace GUI {

// Previous definitions
class MessageDialog;
class wgtDeviceNozzleRack;

// The names of a printer's cameras as the camera picker lists them, in the order given
std::vector<wxString> camera_labels(const std::vector<CameraInfo>& cameras);

enum CameraRecordingStatus {
    RECORDING_NONE,
    RECORDING_OFF_NORMAL,
    RECORDING_OFF_HOVER,
    RECORDING_ON_NORMAL,
    RECORDING_ON_HOVER,
};

enum CameraTimelapseStatus {
    TIMELAPSE_NONE,
    TIMELAPSE_OFF_NORMAL,
    TIMELAPSE_OFF_HOVER,
    TIMELAPSE_ON_NORMAL,
    TIMELAPSE_ON_HOVER,
};

enum PrintingTaskType {
    PRINGINT,
    CALIBRATION,
    NOT_CLEAR
};

enum ExtruderState {
    FILLED_LOAD,
    FILLED_UNLOAD,
    EMPTY_LOAD,
    EMPTY_UNLOAD
};

struct ScoreData
{
    int                                            rating_id;
    int                                            design_id;
    std::string                                    model_id;
    int                                            profile_id;
    int                                            star_count;
    bool                                           success_printed;
    wxString                                       comment_text;
    std::vector<std::string>                       image_url_paths;
    std::set<wxString>                             need_upload_images;
    std::vector<std::pair<wxString, std::string>>  local_to_url_image;
};

typedef std::function<void(BBLModelTask* subtask)> OnGetSubTaskFn;

class ExtruderImage : public wxWindow
{
    ScalableBitmap *m_pipe_filled_load;
    ScalableBitmap *m_pipe_filled_unload;
    ScalableBitmap *m_pipe_empty_load;
    ScalableBitmap *m_pipe_empty_unload;

    ScalableBitmap *m_pipe_filled_load_unselected;
    ScalableBitmap *m_pipe_filled_unload_unselected;
    ScalableBitmap *m_pipe_empty_load_unselected;
    ScalableBitmap *m_pipe_empty_unload_unselected;

    ScalableBitmap *m_left_extruder_active_filled;
    ScalableBitmap *m_left_extruder_active_empty;
    ScalableBitmap *m_left_extruder_unactive_filled;
    ScalableBitmap *m_left_extruder_unactive_empty;

    ScalableBitmap *m_right_extruder_active_filled;
    ScalableBitmap *m_right_extruder_active_empty;
    ScalableBitmap *m_right_extruder_unactive_filled;
    ScalableBitmap *m_right_extruder_unactive_empty;
    
    ScalableBitmap *m_extruder_single_nozzle_empty_load;
    ScalableBitmap *m_extruder_single_nozzle_empty_unload;
    ScalableBitmap *m_extruder_single_nozzle_filled_load;
    ScalableBitmap *m_extruder_single_nozzle_filled_unload;
    
    ExtruderState m_left_ext_state   = {ExtruderState::EMPTY_LOAD};
    ExtruderState m_right_ext_state  = {ExtruderState::EMPTY_LOAD};
    ExtruderState m_single_ext_state = {ExtruderState::EMPTY_LOAD};
    std::vector<ExtruderState> m_multi_extruder_states;
    bool m_generic_nozzle_display{false};

public:
    void update(int nozzle_num, int nozzle_id);
    void update(ExtruderState single_state);
    void update(ExtruderState right_state, ExtruderState left_state);

    void update(ExtruderState state, int idx);

    void msw_rescale();
    void updateGenericSize();
    void setExtruderCount(int nozzle_num);
    void setGenericNozzleDisplay(bool enabled);
    void setExtruderUsed(std::string loc);
    void setExtruderUsed(int nozzle_idx);
    void paintEvent(wxPaintEvent &evt);

    void     render(wxDC &dc);
    bool     m_show_state       = {false};
    int      m_nozzle_num       = 1;
    int      current_nozzle_idx = 0;
    std::string current_nozzle_loc = "";
    wxColour m_colour;

    std::string m_file_name;
    bool   m_ams_loading{false};
    void   doRender(wxDC &dc);
    ExtruderImage(wxWindow *parent, wxWindowID id, int nozzle_num, const wxPoint &pos = wxDefaultPosition, const wxSize &size = wxDefaultSize);
    ~ExtruderImage();
};

class ExtruderSwithingStatus : public wxPanel
{
public:
    ExtruderSwithingStatus(wxWindow *parent);
    ~ExtruderSwithingStatus() = default;

public:
    void updateBy(MachineObject *obj);
    bool has_content_shown() const;

    void msw_rescale();

private:
    void updateBy(const DevExtderSystem* ext_system);
    void showQuitBtn(bool show);
    void showRetryBtn(bool show);

    void on_quit(wxCommandEvent &event);
    void on_retry(wxCommandEvent &event);

private:
    MachineObject *m_obj = nullptr;

    Label  *m_switching_status_label = nullptr;
    Button *m_button_quit      = nullptr;
    Button *m_button_retry     = nullptr;

    /*the last control time*/
    time_t m_last_ctrl_time = 0;
};

class ScoreDialog : public GUI::DPIDialog
{
public:
    ScoreDialog(wxWindow *parent, int design_id, std::string model_id, int profile_id, int rating_id, bool success_printed, int star_count = 0);
    ScoreDialog(wxWindow *parent, ScoreData *score_data);
    ~ScoreDialog();

    int       get_rating_id() { return m_rating_id; }
    ScoreData get_score_data();
    void      set_comment(std::string comment);
    void      set_cloud_bitmap(std::vector<std::string> cloud_bitmaps);

protected:
    enum StatusCode {
        UPLOAD_PROGRESS = 0,
        UPLOAD_EXIST_ISSUE,
        UPLOAD_IMG_FAILED,
        CODE_NUMBER
    };

    std::shared_ptr<int>     m_tocken;
    const int                m_photo_nums = 16;
    int                      m_rating_id;
    int                      m_design_id;
    std::string              m_model_id;
    int                      m_profile_id;
    int                      m_star_count;
    bool                     m_success_printed;
    std::vector<std::string> m_image_url_paths;
    StatusCode               m_upload_status_code;

    struct ImageMsg
    {
        wxString          local_image_url; //local image path
        std::string       img_url_paths; // oss url path
        std::vector<wxPanel *> image_broad;
        bool              is_selected;
        bool              is_uploaded; // load
        wxBoxSizer *      image_tb_broad = nullptr;
    };

    std::vector<ScalableButton *>                  m_score_star;
    wxTextCtrl *                                   m_comment_text  = nullptr;
    Button *                                       m_button_ok     = nullptr;
    Button *                                       m_button_cancel = nullptr;
    Label *                                        m_add_photo     = nullptr;
    Label *                                        m_delete_photo  = nullptr;
    wxGridSizer *                                  m_image_sizer   = nullptr;
    wxStaticText *                                 warning_text    = nullptr;
    std::unordered_map<wxStaticBitmap *, ImageMsg> m_image;
    std::unordered_set<wxStaticBitmap *>           m_selected_image_list;

    void init();
    void update_static_bitmap(wxStaticBitmap *static_bitmap, wxImage image);
    void create_comment_text(const wxString &comment = "");
    void load_photo(const std::vector<std::pair<wxString, std::string>> &filePaths);
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void OnBitmapClicked(wxMouseEvent &event);

    wxBoxSizer * create_broad_sizer(wxStaticBitmap *bitmap, ImageMsg &cur_image_msg);
    wxBoxSizer * get_score_sizer();
    wxBoxSizer * get_star_sizer();
    wxBoxSizer * get_comment_text_sizer();
    wxBoxSizer * get_photo_btn_sizer();
    wxBoxSizer * get_button_sizer();
    wxBoxSizer * get_main_sizer(const std::vector<std::pair<wxString, std::string>> &images = std::vector<std::pair<wxString, std::string>>(), const wxString &comment = "");

    std::set<std::pair<wxStaticBitmap *, wxString>>        add_need_upload_imgs();
    std::pair<wxStaticBitmap *, ImageMsg>                  create_local_thumbnail(wxString &local_path);
    std::pair<wxStaticBitmap *, ImageMsg>                  create_oss_thumbnail(std::string &oss_path);

};

// a small self-drawn badge, ported from Studio's wgtCircleItem
class RackNozzleBadge : public wxPanel
{
public:
    explicit RackNozzleBadge(wxWindow* parent);
    void SetInfo(int number, const wxString& text);
    void Rescale();

private:
    void     OnPaint(wxPaintEvent& evt);
    int      m_number = -1;
    wxString m_text;
};

class PrintingTaskPanel : public wxPanel
{
public:
    PrintingTaskPanel(wxWindow* parent, PrintingTaskType type);
    ~PrintingTaskPanel();
    void create_panel(wxWindow* parent);


private:
    MachineObject*  m_obj{nullptr};
    ScalableBitmap  m_thumbnail_placeholder;
    std::string     m_thumbnail_bmp_display_name;
    wxBitmap        m_thumbnail_bmp_display;
    ScalableBitmap  m_bitmap_use_time;
    ScalableBitmap  m_bitmap_use_weight;
    ScalableBitmap  m_bitmap_background;

    wxPanel *       m_panel_printing_title;
    wxPanel*        m_staticline;
    wxPanel*        m_panel_error_txt;

    wxBoxSizer*     m_printing_sizer;
    wxStaticText *  m_staticText_printing;
    wxStaticText*   m_staticText_subtask_value;
    wxStaticText*   m_staticText_consumption_of_time;
    wxStaticText*   m_staticText_consumption_of_weight;
    wxStaticText*   m_printing_stage_value;
    ScalableButton* m_question_button;
    wxStaticText*   m_staticText_profile_value;
    wxStaticText*   m_staticText_progress_percent;
    wxStaticText*   m_staticText_progress_percent_icon;
    wxStaticText*   m_staticText_progress_left;
    // Orca: show print end time
    wxStaticText * m_staticText_progress_end;
    wxStaticText*  m_staticText_subtitle{ nullptr }; // subtitle under the design title
    wxStaticText*   m_staticText_layers;
    wxStaticText *  m_has_rated_prompt;
    wxStaticText *  m_request_failed_info;
    wxStaticBitmap* m_bitmap_thumbnail;
    int             m_plate_index { -1 };
    wxStaticBitmap* m_bitmap_static_use_time;
    wxStaticBitmap* m_bitmap_static_use_weight;
    ScalableButton* m_button_pause_resume;
    ScalableButton* m_button_abort;
    Button*         m_button_partskip;
    Button*         m_button_market_scoring;
    Button*         m_button_clean;
    Button *                      m_button_market_retry;
    wxPanel *                     m_score_subtask_info;
    wxPanel *                     m_score_staticline;
    wxPanel *                     m_request_failed_panel;
    wxPanel                      *m_printing_stage_underline;
    wxPanel                      *m_printing_stage_panel;

    // score page
    int                           m_star_count;
    std::vector<ScalableButton *> m_score_star;
    bool                          m_star_count_dirty = false;

    // partskip button
    int m_part_skipped_count{ 0 };
    int m_part_skipped_dirty{ 0 };

    ProgressBar*    m_gauge_progress;
    Label* m_error_text;
    PrintingTaskType m_type;
    int m_brightness_value{ -1 };

public:
    void init_bitmaps();
    void init_scaled_buttons();
    void error_info_reset();
    void show_error_msg(wxString msg);
    void reset_printing_value();
    void msw_rescale();

public:
    void enable_partskip_button(MachineObject* obj, bool enable);
    void enable_pause_resume_button(bool enable, std::string type);
    void enable_abort_button(bool enable);
    void update_subtask_name(wxString name);
    void update_task_subtitle(const wxString& subtitle);
    void update_stage_value(wxString stage, int val);
    void update_stage_value_with_machine(wxString stage, int val, MachineObject* obj = nullptr);
    void on_stage_clicked(wxMouseEvent& event);

    // Public interface to update remaining time text in the thermal dialog
    void update_thermal_remaining_time(MachineObject* obj);
    void update_progress_percent(wxString percent, wxString icon);
    void update_left_time(wxString time);
    void update_left_time(int mc_left_time, bool is_printing_finished = false);
    // The estimated end time, or a status such as "Finished", under the progress bar.
    void update_end_time(const wxString& text);
    void show_layers_num(bool show) { m_staticText_layers->Show(show); }
    // The time left and the finish time; a rack calibration hides them, as the slicer cannot estimate the printer's own steps.
    void show_time_left(bool show) { m_staticText_progress_left->Show(show); m_staticText_progress_end->Show(show); }
    void update_layers_num(bool show, wxString num = wxEmptyString);
    void show_priting_use_info(bool show, wxString time = wxEmptyString, wxString weight = wxEmptyString);
    void show_profile_info(bool show, wxString profile = wxEmptyString);
    void set_thumbnail_img(const wxBitmap& bmp, const std::string& bmp_name);
    void set_brightness_value(int value) { m_brightness_value = value; }
    void set_plate_index(int plate_idx = -1);
    void market_scoring_show();
    void market_scoring_hide();

public:
    ScalableButton* get_abort_button() {return m_button_abort;};
    ScalableButton* get_pause_resume_button() {return m_button_pause_resume;};
    Button* get_partskip_button() { return m_button_partskip; };
    Button* get_market_scoring_button() {return m_button_market_scoring;};
    Button * get_market_retry_buttom() { return m_button_market_retry; };
    Button* get_clean_button() {return m_button_clean;};
    wxStaticBitmap* get_bitmap_thumbnail() {return m_bitmap_thumbnail;};
    wxPanel *  get_request_failed_panel() { return m_request_failed_panel; }
    int get_star_count() { return m_star_count; }
    void set_star_count(int star_count);
    std::vector<ScalableButton *> &get_score_star() { return m_score_star; }
    bool get_star_count_dirty() { return m_star_count_dirty; }
    void set_star_count_dirty(bool dirty) { m_star_count_dirty = dirty; }
    int get_part_skipped_count() { return m_part_skipped_count; }
    void set_part_skipped_count(int count) { m_part_skipped_count = count; }
    int get_part_skipped_dirty() { return m_part_skipped_dirty; }
    void set_part_skipped_dirty(int dirty) { m_part_skipped_dirty = dirty; }
    void                           set_has_reted_text(bool has_rated);
    void paint(wxPaintEvent&);
};

class StatusBasePanel : public wxScrolledWindow, public StagedBuild
{
protected:
    wxBitmap m_item_placeholder;
    ScalableBitmap m_thumbnail_placeholder;
    ScalableBitmap m_thumbnail_brokenimg;
    ScalableBitmap m_thumbnail_sdcard;
    wxBitmap m_bitmap_item_prediction;
    wxBitmap m_bitmap_item_cost;
    wxBitmap m_bitmap_item_print;
    ScalableBitmap m_bitmap_speed;
    ScalableBitmap m_bitmap_speed_active;
    ScalableBitmap m_bitmap_axis_home;
    ScalableBitmap m_bitmap_lamp_on;
    ScalableBitmap m_bitmap_lamp_off;
    ScalableBitmap m_bitmap_fan_on;
    ScalableBitmap m_bitmap_fan_off;
    ScalableBitmap m_bitmap_use_time;
    ScalableBitmap m_bitmap_use_weight;
    wxBitmap m_bitmap_extruder_empty_load;
    wxBitmap m_bitmap_extruder_filled_load;
    wxBitmap m_bitmap_extruder_empty_unload;
    wxBitmap m_bitmap_extruder_filled_unload;
    wxBitmap m_bitmap_extruder_now;

    CameraRecordingStatus m_state_recording{CameraRecordingStatus::RECORDING_NONE};
    CameraTimelapseStatus m_state_timelapse{CameraTimelapseStatus::TIMELAPSE_NONE};


    CameraItem *m_setting_button;

    wxBitmap m_bitmap_camera;
    ScalableBitmap m_bitmap_sdcard_state_normal;
    ScalableBitmap m_bitmap_sdcard_state_abnormal;
    ScalableBitmap m_bitmap_sdcard_state_no;
    ScalableBitmap m_bitmap_recording_on;
    ScalableBitmap m_bitmap_recording_off;
    ScalableBitmap m_bitmap_timelapse_on;
    ScalableBitmap m_bitmap_timelapse_off;
    ScalableBitmap m_bitmap_vcamera_on;
    ScalableBitmap m_bitmap_vcamera_off;
    ScalableBitmap m_bitmap_switch_camera;

    /* title panel */
    wxPanel *       media_ctrl_panel;
    wxPanel *       m_panel_monitoring_title;
    wxPanel *       m_panel_printing_title;
    wxPanel *       m_panel_control_title;

    wxStaticText*   m_staticText_consumption_of_time;
    wxStaticText *  m_staticText_consumption_of_weight;
    Label *         m_staticText_monitoring;
    wxStaticText *  m_staticText_timelapse;
    SwitchButton *  m_bmToggleBtn_timelapse;

    wxStaticText *m_mqtt_source;

    wxStaticBitmap *m_bitmap_camera_img;
    wxStaticBitmap *m_bitmap_recording_img;
    wxStaticBitmap *m_bitmap_timelapse_img;
    wxStaticBitmap* m_bitmap_vcamera_img;
    wxStaticBitmap *m_bitmap_sdcard_img;
    wxStaticBitmap *m_bitmap_static_use_time;
    wxStaticBitmap *m_bitmap_static_use_weight;
    wxStaticBitmap* m_camera_switch_button;
    ::ComboBox*     m_camera_selector{nullptr}; // the printer's cameras, shown only for a printer with several


    wxMediaCtrl3 *  m_media_ctrl;
    MediaPlayCtrl * m_media_play_ctrl{nullptr};

    Label *         m_staticText_printing;
    wxStaticBitmap *m_bitmap_thumbnail;
    wxStaticText *  m_staticText_subtask_value;
    wxStaticText *  m_printing_stage_value;
    wxStaticText *  m_staticText_profile_value;
    ProgressBar*    m_gauge_progress;
    wxStaticText *  m_staticText_progress_percent;
    wxStaticText *  m_staticText_progress_percent_icon;
    wxStaticText *  m_staticText_progress_left;
    wxStaticText *  m_staticText_layers;
    Button *        m_button_report;
    Button *        m_button_partskip;
    ScalableButton *m_button_pause_resume;
    ScalableButton *m_button_abort;
    Button *        m_button_clean;
    wxWebView *     m_custom_camera_view{nullptr};
    std::unique_ptr<WebMediaController> m_web_media_controller;
    bool            m_custom_camera_applied{false};
    bool            m_custom_camera_live{false};   // the custom source is loaded, not about:blank
    wxWindow*       m_device_page{nullptr};        // its wxEVT_SHOW reports the Device tab shown or hidden
    wxTopLevelWindow* m_top_window{nullptr};       // its wxEVT_ICONIZE reports the window minimized or restored

    wxSimplebook*   m_extruder_book;
    std::vector<ExtruderImage *> m_extruderImage;

    SwitchBoard *   m_nozzle_btn_panel;
    ::ComboBox*     m_generic_nozzle_selector{nullptr}; // in place of m_nozzle_btn_panel for the toolheads above
    std::vector<int> m_generic_nozzle_ids;              // the toolhead of each of its items
    int             m_generic_nozzle_selector_count{0};

    wxStaticText *  m_text_tasklist_caption;

    Label *  m_staticText_control;
    ImageSwitchButton *m_switch_lamp;
    // The separator before the lamp switch, hidden with it.
    StaticLine        *m_lamp_separator = nullptr;
    int               m_switch_lamp_timeout{0};
    ImageSwitchButton *m_switch_speed;

    /* TempInput */
    wxBoxSizer *    m_misc_ctrl_sizer;
    StaticBox*      m_fan_panel;
    StaticLine *    m_line_nozzle;
    wxWindowID      m_nozzle_temp_control_id{wxID_ANY};
    wxWindow*       m_temp_nozzle_parent{nullptr};
    wxBoxSizer*     m_temp_nozzle_sizer{nullptr};
    size_t          m_temp_nozzle_active_count{0};
    RackNozzleBadge* m_h3c_nozzle_badge{ nullptr }; // active hotend on a direct-connected rack

    std::vector<TempInput*> m_tempCtrl_nozzles;
    std::vector<int> m_temp_nozzle_timeouts;

    // Last (dev_id, device toolhead count, preset nozzle count) we warned about, to avoid log spam.
    std::string m_last_mismatch_dev_id;
    int         m_last_mismatch_device_count{-1};
    int         m_last_mismatch_preset_count{-1};

    // Every toolhead of a printer agent other than Bambu's with several, shown instead of the nozzle controls
    wxWindow*               m_temp_ctrl_parent{nullptr};
    wxBoxSizer*             m_toolhead_temp_sizer{nullptr};
    std::vector<TempInput*> m_toolhead_temp_ctrls;
    std::vector<int>        m_toolhead_temp_timeouts;
    int                     m_toolhead_temp_input{-1}; // the toolhead whose target temperature is being typed
    wxWindowID              m_toolhead_temp_id{wxID_ANY};
    TempInput *     m_tempCtrl_bed;
    int             m_temp_bed_timeout {0};
    TempInput *     m_tempCtrl_chamber;
    int             m_temp_chamber_timeout {0};
    // The filament box heater of a printer agent other than Bambu's, shown only while the printer reports one
    StaticLine*     m_line_filament_box{nullptr};
    TempInput*      m_tempCtrl_filament_box{nullptr};
    int             m_temp_filament_box_timeout{0};
    FanSwitchButton *m_switch_nozzle_fan;
    int             m_switch_nozzle_fan_timeout{0};
    FanSwitchButton *m_switch_printing_fan;
    int             m_switch_printing_fan_timeout{0};
    FanSwitchButton *m_switch_cham_fan;
    FanSwitchButton *m_switch_fan;
    int             m_switch_cham_fan_timeout{0};
    wxPanel*        m_switch_block_fan;
    int             m_nozzle_num{ 0 };
    int             m_current_nozzle_id{ 0 };

    float           m_fixed_aspect_ratio{1.8};

    AxisCtrlButton *m_bpButton_xy;
    //wxStaticText *  m_staticText_xy;
    Button *        m_bpButton_z_10;
    Button *        m_bpButton_z_1;
    Button *        m_bpButton_z_down_1;
    Button *        m_bpButton_z_down_10;
    //Button *        m_button_unload;
    wxStaticText *  m_staticText_z_tip;
    Label *         m_extruder_label;
    Button *        m_bpButton_e_10;
    Button *        m_bpButton_e_down_10;
    ExtruderSwithingStatus *m_extruder_switching_status;

    wxPanel *       m_temp_temp_line;
    wxPanel *       m_temp_extruder_line;
    wxBoxSizer*     m_ams_list;
    wxStaticText *  m_ams_debug;
    bool            m_show_ams_group{false};
    bool            m_show_filament_group{ false };

    /* AMS control box <-> live nozzle-rack panel toggle (rack printers only) */
    SwitchBoard*    m_ams_rack_switch{ nullptr };

    AMSControl*     m_ams_control;
    StaticBox*      m_ams_control_box;
    wxStaticBitmap *m_ams_extruder_img;
    wxStaticBitmap* m_bitmap_extruder_img;

    wgtDeviceNozzleRack* m_panel_nozzle_rack{ nullptr };

    wxPanel *       m_panel_separator_right;
    wxPanel *       m_panel_separotor_bottom;
    wxGridBagSizer *m_tasklist_info_sizer{nullptr};
    wxBoxSizer *    m_printing_sizer;
    wxBoxSizer *    m_tasklist_sizer;
    wxBoxSizer *    m_tasklist_caption_sizer;
    wxPanel*        m_panel_error_txt;
    wxPanel*        m_staticline;
    Label *         m_error_text;
    wxStaticText*   m_staticText_calibration_caption;
    wxStaticText*   m_staticText_calibration_caption_top;
    wxStaticText*   m_calibration_text;
    Button*         m_parts_btn;
    Button*         m_options_btn;
    Button*         m_safety_btn;
    Button*         m_calibration_btn;
    // An OPCP printer's emergency stop and G-code console in the Control header, and its motors-off
    // button under the axis controls; hidden for every other printer.
    Button*         m_emergency_stop_btn{nullptr};
    Button*         m_console_btn{nullptr};
    Button*         m_motors_off_btn{nullptr};
    StepIndicator*  m_calibration_flow;

    wxPanel *       m_machine_ctrl_panel;
    wxPanel *       m_scale_panel;
    Label*          m_title_filament_loading{nullptr};
    wxStaticBitmap* m_img_filament_loading;
    PrintingTaskPanel *       m_project_task_panel;

    FilamentLoad* m_filament_step;
    wxStaticBitmap *m_filament_load_img;

    Button *m_button_retry {nullptr};
    Button *m_fila_change_abort {nullptr}; // Orca: filament-change Stop button
    // Confirms that the filament comes out of the nozzle, while an OPCP printer waits for it at
    // ams_status sub 0x06 (OPCP 06, print.ams_control).
    Button *m_fila_change_done {nullptr};
    StaticBox* m_filament_load_box;

    // Virtual event handlers, override them in your derived class
    virtual void on_subtask_partskip(wxCommandEvent &event) { event.Skip(); }
    virtual void on_subtask_pause_resume(wxCommandEvent &event) { event.Skip(); }
    virtual void on_subtask_abort(wxCommandEvent &event) { event.Skip(); }
    virtual void on_lamp_switch(wxCommandEvent &event) { event.Skip(); }
    virtual void on_bed_temp_kill_focus(wxFocusEvent &event) { event.Skip(); }
    virtual void on_bed_temp_set_focus(wxFocusEvent &event) { event.Skip(); }
    virtual void on_nozzle_temp_kill_focus(wxFocusEvent &event) { event.Skip(); }
    virtual void on_nozzle_temp_set_focus(wxFocusEvent &event) { event.Skip(); }
    virtual void on_nozzle_fan_switch(wxCommandEvent &event) { event.Skip(); }
    virtual void on_printing_fan_switch(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_z_up_10(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_z_up_1(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_z_down_1(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_z_down_10(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_e_up_10(wxCommandEvent &event) { event.Skip(); }
    virtual void on_axis_ctrl_e_down_10(wxCommandEvent &event) { event.Skip(); }
    virtual void on_nozzle_selected(wxCommandEvent &event) { event.Skip(); }

public:
    StatusBasePanel(wxWindow *      parent,
                    wxWindowID      id    = wxID_ANY,
                    const wxPoint & pos   = wxDefaultPosition,
                    const wxSize &  size  = wxDefaultSize,
                    long            style = wxTAB_TRAVERSAL,
                    const wxString &name  = wxEmptyString);

    ~StatusBasePanel();

    MachineObject* obj{nullptr};
    void init_bitmaps();
    wxBoxSizer *create_monitoring_page();
    wxBoxSizer *create_machine_control_page(wxWindow *parent);

    wxBoxSizer *create_temp_axis_group(wxWindow *parent);
    wxBoxSizer *create_temp_control(wxWindow *parent);
    TempInput* create_nozzle_temp_control(wxWindow *parent, wxWindowID id);
    void set_temp_input_colors(TempInput* temp_ctrl);
    void ensure_nozzle_temp_controls(size_t count);
    wxBoxSizer *create_misc_control(wxWindow *parent);
    wxBoxSizer *create_axis_control(wxWindow *parent);
    wxPanel *create_bed_control(wxWindow *parent);
    wxBoxSizer *create_extruder_control(wxWindow *parent);

    void reset_temp_misc_control();
    uint32_t before_error_code = 0;
    uint32_t skip_print_error = 0;
    wxBoxSizer *create_ams_group(wxWindow *parent);
    wxBoxSizer *create_settings_group(wxWindow *parent);
    wxBoxSizer* create_filament_group(wxWindow* parent);

	void           expand_filament_loading(wxMouseEvent &e);
    void           show_ams_group(bool show = true);
    void show_filament_load_group(bool show = true);
    MediaPlayCtrl* get_media_play_ctrl() {return m_media_play_ctrl;};
    void apply_custom_camera_source(const std::string& url);
    void sync_custom_camera_source(const std::string& url);

    void jump_to_Rack();

private:
    void on_ams_rack_switch(wxCommandEvent& event);
    void show_custom_camera(const std::string& url);
    void refresh_custom_camera_load();
    void on_custom_camera_show_hide(wxShowEvent& event);
    void on_custom_camera_iconize(wxIconizeEvent& event);
    bool custom_camera_on_screen() const;
    void on_camera_switch_toggled(wxMouseEvent& event);
};


class StatusPanel : public StatusBasePanel
{
private:
    friend class MonitorPanel;
    struct DeviceDialogSlot
    {
        CalibrationEntryHandle entry;
        wxWeakRef<wxDialog>    dialog;
        bool                   dispatching{false};
        bool                   updating{false};
    };

    class DeviceDialogGuard
    {
    public:
        DeviceDialogGuard(StatusPanel* owner, bool activation, const std::string& calibration_id);
        ~DeviceDialogGuard();
        StatusPanel* owner() const;

    private:
        wxWeakRef<wxWindow> panel;
        bool                activation{false};
        std::string         m_calibration_id;
    };

    void wire_controls();
    bool load_thumbnail_from_url(const wxString &url, MachineObject *obj);
    void sync_nozzle_temp_controls(size_t count);
    wxDialog* ensure_device_dialog(DeviceDialogSlot& slot, const CalibrationEntryHandle& entry, wxWindow* parent,
                                   const DeviceDialogGuard& guard);
    void update_device_dialog(DeviceDialogSlot& slot, MachineObject* machine, const std::string& calibration_id);
    bool activate_hardware_calibration(CalibrationEntryHandle entry);
    void retire_removed_device_dialogs();
    void schedule_device_dialog_retirement();

protected:
    std::shared_ptr<SliceInfoPopup> m_slice_info_popup;
    std::shared_ptr<ImageTransientPopup> m_image_popup;
    std::shared_ptr<CameraPopup> m_camera_popup;
    std::set<int> rated_model_id;
    AMSSetting *m_ams_setting_dlg{nullptr};
    PrinterPartsDialog*  print_parts_dlg { nullptr };
    PrintOptionsDialog*     print_options_dlg { nullptr };
    SafetyOptionsDialog*    safety_options_dlg { nullptr };
    std::map<std::string, DeviceDialogSlot> m_device_calibration_dialogs;
    CalibrationSubscription                 m_device_calibration_subscription;
    AMSMaterialsSetting*                    m_filament_setting_dlg{nullptr};

    wxWeakRef<DeviceErrorDialog> m_print_error_dlg;
    std::string       m_error_dialog_device;
    std::string       m_error_dialog_message;
    uint32_t          m_last_print_error = 0;
    std::string       m_last_print_error_raw;
    std::uint64_t     m_last_print_error_episode = 0;
    SecondaryCheckDialog* abort_dlg = nullptr;
    SecondaryCheckDialog* con_load_dlg = nullptr;
    MessageDialog *       ctrl_e_hint_dlg             = nullptr;

    SecondaryCheckDialog* sdcard_hint_dlg = nullptr;

    FanControlPopupNew* m_fan_control_popup{nullptr};
    // The open G-code console (GcodeConsoleDialog), which closes itself when another printer is selected.
    wxWeakRef<wxDialog> m_console;

    PartSkipDialog*         m_partskip_dlg{nullptr};

    wxString     m_request_url;
    bool         m_start_loading_thumbnail = false;
    bool         m_load_sdcard_thumbnail = false;
    // The read of a cloud printer's job picture that is under way; an answer to another read is dropped.
    std::shared_ptr<int>                  m_job_picture_read;
    int                                   m_job_picture_tries = 0; // left for the job m_request_url names
    std::chrono::steady_clock::time_point m_job_picture_next_try;
    int          m_last_sdcard    = -1;
    int          m_last_recording = -1;
    int          m_last_timelapse = -1;
    int          m_last_extrusion = -1;
    int          m_last_vcamera   = -1;
    int          m_model_mall_request_count = 0;
    nlohmann::json m_rating_result;

    wxWebRequest web_request;
    bool bed_temp_input    = false;
    bool nozzle_temp_input = false;
    bool request_model_info_flag = false;
    int speed_lvl = 1; // 0 - 3
    int speed_lvl_timeout {0};
    boost::posix_time::ptime speed_dismiss_time;
    bool m_show_mode_changed = false;
    std::map<wxString, wxImage> img_list; // key: url, value: wxBitmap png Image
    std::map<std::string, std::string> m_print_connect_types;
    std::vector<Button *>       m_buttons;
    int last_status;
    ScoreData *m_score_data = nullptr;
    wxBitmap* calib_bitmap = nullptr;
    CalibMode m_calib_mode;
    CalibrationMethod m_calib_method;
    int cali_stage;
    PrintingTaskType m_current_print_mode = PrintingTaskType::NOT_CLEAR;

    void init_scaled_buttons();
    void create_tasklist_info();
    void show_task_list_info(bool show = true);
    void update_tasklist_info();

    void on_market_scoring(wxCommandEvent &event);
    void on_market_retry(wxCommandEvent &event);
    void on_subtask_partskip(wxCommandEvent &event);
    void on_subtask_pause_resume(wxCommandEvent &event);
    void on_subtask_abort(wxCommandEvent &event);
    void on_print_error_clean(wxCommandEvent &event);
    void error_info_reset();
    void destroy_error_dialog();
    void show_recenter_dialog();
    static bool is_homing(const MachineObject* obj);
    void update_home_state(MachineObject* obj);
    std::string m_last_home_state;

    /* axis control */
    bool check_axis_z_at_home(MachineObject* obj);
    void axis_ctrl_z(float distance);
    void on_axis_ctrl_xy(wxCommandEvent &event);
    void on_axis_ctrl_z_up_10(wxCommandEvent &event);
    void on_axis_ctrl_z_up_1(wxCommandEvent &event);
    void on_axis_ctrl_z_down_1(wxCommandEvent &event);
    void on_axis_ctrl_z_down_10(wxCommandEvent &event);
    void on_axis_ctrl_e_up_10(wxCommandEvent &event);
    void on_axis_ctrl_e_down_10(wxCommandEvent &event);
    void axis_ctrl_e_hint(bool up_down);

    void on_nozzle_selected(wxCommandEvent &event);
    /* temp control */
    void on_bed_temp_kill_focus(wxFocusEvent &event);
    void on_bed_temp_set_focus(wxFocusEvent &event);
    void on_set_bed_temp();
    void on_nozzle_temp_kill_focus(wxFocusEvent &event);
    void on_nozzle_temp_set_focus(wxFocusEvent &event);
    void on_set_nozzle_temp(int nozzle_id);
    void on_set_chamber_temp(long chamber_temp);
    void on_set_filament_box_temp(long temp);

    /* extruder apis */
    void on_ams_load(SimpleEvent &event);
    void on_ams_load_curr();
    void        h3c_compute_load_errors(const std::string& ams_id, const std::string& slot_id, wxString& load_error_info, wxString& unload_error_info);
    void on_ams_load_vams(wxCommandEvent& event);
    void on_ams_switch(SimpleEvent &event);
    void on_ams_unload(SimpleEvent &event);
    void on_ams_filament_backup(SimpleEvent& event);
    void on_ams_setting_click(SimpleEvent& event);
    void on_filament_edit(wxCommandEvent &event);
    void on_ext_spool_edit(wxCommandEvent &event);
    void on_ams_refresh_rfid(wxCommandEvent &event);
    void on_ams_guide(wxCommandEvent &event);
    void on_ams_retry(wxCommandEvent &event);

    void on_fan_changed(wxCommandEvent& event);
    void on_switch_speed(wxCommandEvent& event);
    void on_lamp_switch(wxCommandEvent &event);
    void on_printing_fan_switch(wxCommandEvent &event);
    void on_nozzle_fan_switch(wxCommandEvent &event);
    void on_thumbnail_enter(wxMouseEvent &event);
    void on_thumbnail_leave(wxMouseEvent &event);
    void refresh_thumbnail_webrequest(wxMouseEvent& event);
    void on_switch_vcamera(wxMouseEvent &event);
    void on_camera_enter(wxMouseEvent &event);
    void on_camera_leave(wxMouseEvent& event);
    void on_camera_source_change(wxCommandEvent& event);
    void on_auto_leveling(wxCommandEvent &event);
    void on_xyz_abs(wxCommandEvent &event);


    void on_show_parts_options(wxCommandEvent& event);
    /* OPCP printer controls */
    void on_emergency_stop(wxCommandEvent& event);
    void on_motors_off(wxCommandEvent& event);
    void on_show_console(wxCommandEvent& event);
    // Shows Emergency stop and Motors off where the printer's agent takes their commands, greys out one the
    // printer answered "unsupported command" (MachineObject::offers_command()), and takes motors off while
    // no job holds them.
    void update_opcp_controls(MachineObject* obj);
    /* print options */
    void on_show_print_options(wxCommandEvent &event);
    /* safety options */
    void on_show_safety_options(wxCommandEvent &event);

    /* calibration */
    void on_start_calibration(wxCommandEvent &event);


    /* update apis */
    void update(MachineObject* obj);
    void show_printing_status(bool ctrl_area = true, bool temp_area = true);
    void update_left_time(int mc_left_time);
    void update_basic_print_data(bool def = false);
    void update_model_info();
    void update_subtask(MachineObject* obj);
    void update_partskip_subtask(MachineObject *obj);
    void update_cloud_subtask(MachineObject *obj);
    void update_sdcard_subtask(MachineObject *obj);
    void read_cloud_job_picture(MachineObject *obj);
    void show_loaded_thumbnail(const wxImage &img);
    void update_temp_ctrl(MachineObject *obj);
    void check_extruder_count_mismatch(MachineObject* obj);
    void update_misc_ctrl(MachineObject *obj);
    void update_ams(MachineObject* obj);
    void update_rack(MachineObject* obj);
    // Draws each tool's filament road from the slot that feeds it, or clears it when the tool is empty.
    void update_tool_roads(MachineObject* obj);
    void update_filament_loading_panel(MachineObject* obj);

    void update_extruder_status(MachineObject* obj);
    void update_ams_control_state(std::string ams_id, std::string slot_id);
    void update_cali(MachineObject* obj);
    void update_calib_bitmap();

    void reset_printing_values();
    void on_webrequest_state(wxWebRequestEvent &evt);
    bool is_task_changed(MachineObject* obj);

    /* camera */
    void update_camera_state(MachineObject* obj);
    void update_camera_selector(MachineObject* obj, bool custom_source);
    // Switches the Device tab to the printer's camera at `index`, keeping it playing if it was
    void select_printer_camera(int index, bool remember);
    std::string m_camera_restored_for; // the printer whose saved camera choice has been applied

    /* toolheads of a printer agent other than Bambu's */
    // Whether obj's toolheads are listed one by one, as no Bambu printer's are
    static bool shows_toolhead_list(const MachineObject* obj);
    // Returns whether the layout changed
    bool update_toolhead_temps(MachineObject* obj);
    // Returns whether the layout changed
    bool update_filament_box_temp(MachineObject* obj);
    void update_generic_nozzle_selector(MachineObject* obj);
    void clear_toolhead_controls();
    void on_set_toolhead_temp(int toolhead_id);
    void on_generic_nozzle_selected(wxCommandEvent& event);
    bool show_vcamera = false;

    // partskip button
    void update_partskip_button(MachineObject* obj);

    // printer parts options
    void update_printer_parts_options(MachineObject* obj);

public:
    void update_error_message();
    // Keep the status dialog tied to the selected machine even when the status
    // page is not the one being updated. Destroys a stale dialog without
    // acknowledging it and never opens a new one.
    void synchronize_error_dialog(MachineObject* selected);
    // Retire a status dialog for `selected` without constructing the monitor tab.
    static void retire_status_dialog_for_notice(MachineObject* selected);

public:
    StatusPanel(wxWindow *      parent,
                wxWindowID      id    = wxID_ANY,
                const wxPoint & pos   = wxDefaultPosition,
                const wxSize  & size  = wxDefaultSize,
                long            style = wxTAB_TRAVERSAL,
                const wxString &name  = wxEmptyString);
    ~StatusPanel();

    enum ThumbnailState {
        PLACE_HOLDER = 0,
        BROKEN_IMG = 1,
        TASK_THUMBNAIL = 2,
        SDCARD_THUMBNAIL = 3,
        STATE_COUNT = 4
    };

    BBLSubTask *   last_subtask{nullptr};
    std::string    last_profile_id;
    std::string    last_task_id;
    long long      last_tray_exist_bits { -1 };
    long long      last_ams_exist_bits { -1 };
    long long      last_tray_is_bbl_bits{ -1 };
    long long      last_read_done_bits{ -1 };
    long           last_ams_version { -1 };
    std::optional<int> last_cali_version;

    enum ThumbnailState task_thumbnail_state {ThumbnailState::PLACE_HOLDER};
    std::vector<int> last_stage_list_info;

    bool is_stage_list_info_changed(MachineObject* obj);

    void set_default();
    void show_status(int status);
    void set_hold_count(int& count);

    void rescale_camera_icons();
    void on_sys_color_changed();
    void msw_rescale();
};
}
}
#endif
