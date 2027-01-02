#ifndef slic3r_GUI_SendToSDcard_hpp_
#define slic3r_GUI_SendToSDcard_hpp_

#include <string>
#include "slic3r/Utils/PrinterTransport.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "slic3r/GUI/Widgets/HyperLink.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/PrePrintChecker.hpp"
#include <vector>
#include <map>
#include <memory>
#include "slic3r/GUI/Jobs/Worker.hpp"
#include <wx/datetime.h>
#include <wx/event.h>
#include "slic3r/GUI/GUI_App.hpp"
#include <cstddef>
#include <cstdint>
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
#include <wx/hyperlink.h>
#include <wx/button.h>
#include <wx/dialog.h>
#include <wx/popupwin.h>
#include <wx/spinctrl.h>
#include <wx/wrapsizer.h>
#include <wx/srchctrl.h>

#include "slic3r/Utils/IPrinterUploadSession.hpp"
#include "SelectMachine.hpp"
#include "GUI_Utils.hpp"
#include "wxExtensions.hpp"
#include "DeviceManager.hpp"
#include "Plater.hpp"
#include "BBLStatusBar.hpp"
#include "BBLStatusBarSend.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/ScrolledWindow.hpp"
#include <wx/simplebook.h>
#include <wx/hashmap.h>
#include "Widgets/AnimaController.hpp"
#include "Widgets/RadioBox.hpp"


namespace Slic3r {
namespace GUI {

// The outcome of starting the upload destination selected before export.
enum class SendUploadStart {
    UploadStarted,             // the selected session prepared the upload
    AbortedTargetChanged,      // the frozen device/agent/generation/epoch session is gone
    AbortedStorageUnavailable, // the frozen destination is no longer offered or available
    AbortedPrepareFailed,      // the selected session refused to prepare; never fall back
    UseSendJob,                // no upload destination was selected before export
};

// Starts the upload session selected before export. A nonempty frozen destination must still
// be available; a selected session that became stale or failed to prepare aborts instead of
// falling back to the ordinary SendJob path.
SendUploadStart start_selected_upload(IPrinterUploadSession* session, PrinterTransportContext& context,
                                      bool upload_selected, const std::string& frozen_storage,
                                      bool session_current, bool destination_available,
                                      const std::string& path, const std::string& filename);

// Whether a discovered upload destination can accept an upload for `obj`'s current storage state.
// `allow_abnormal_storage` is the abnormal removable-media opt-in the ordinary SendJob path uses.
bool upload_storage_available(const MachineObject* obj, const PrinterUploadStorage& storage,
                              bool allow_abnormal_storage);

// Whether a discovered upload destination is internal storage for `obj`'s live canonical medium,
// which decides its displayed label and availability rules.
bool upload_destination_is_internal(const MachineObject* obj, const PrinterUploadStorage& storage);

// Upload discovery state for the selected printer.
enum class UploadDiscoveryState { Idle, Pending, Ready, Unsupported, Failed };

// One discovered destination together with the presentation and availability computed from the
// printer's current canonical storage state.
struct UploadDestination
{
    PrinterUploadStorage storage;
    bool                 internal  = false;
    bool                 available = false;
};

// What a single-file send should do for the dialog's upload discovery state.
enum class SendUploadPlan {
    Blocked,  // discovery is pending or failed without a permitted usable fallback
    SendJob,  // ordinary SendJob path
    Upload,   // upload through the discovered session
};

SendUploadPlan send_upload_plan(UploadDiscoveryState discovery, PrinterUploadFailureAction failure_action,
                                bool usable_storage);

// The dialog status for a failed storage discovery: stopping shows the init failure, a
// provider-authorized fallback without usable storage reports no storage, and a permitted
// fallback is ready to send.
PrintDialogStatus upload_discovery_failure_status(PrinterUploadFailureAction failure_action, bool usable_storage);

// Whether the printer has storage the ordinary SendJob path can write to.
bool upload_send_job_storage_available(const MachineObject* obj, bool allow_abnormal_storage);

// Whether the selected opaque token is offered and currently available.
bool upload_storage_selected_available(const MachineObject* obj, const std::vector<UploadDestination>& destinations,
                                       const std::string& storage, bool allow_abnormal_storage);

// Resolves each discovered storage against `obj`'s current canonical storage state.
std::vector<UploadDestination> upload_destinations(const MachineObject* obj,
                                                   const std::vector<PrinterUploadStorage>& storages,
                                                   bool allow_abnormal_storage);
// Recomputes internal/available in place; true when either changed.
bool refresh_upload_destinations(const MachineObject* obj, std::vector<UploadDestination>& destinations,
                                 bool allow_abnormal_storage);

// Keeps a previous selection while that destination remains offered and available; otherwise
// selects the first available destination, leaving the selection empty when none is available.
std::string upload_selection_for_destinations(const std::vector<UploadDestination>& destinations,
                                              const std::string& previous_selection);

// Whether a callback captured for a frozen upload session still matches the live session binding.
bool upload_binding_is_current(std::uint64_t frozen_epoch, const std::string& frozen_dev_id,
                               const std::weak_ptr<IPrinterAgent>& frozen_agent, std::uint64_t frozen_generation,
                               std::uint64_t current_epoch, const std::string& current_dev_id,
                               const std::weak_ptr<IPrinterAgent>& current_agent, std::uint64_t current_generation);

class SendToPrinterDialog : public DPIDialog
{
private:
    void init_bind();
    void init_timer();

    int                                 m_print_plate_idx;
    int                                 m_print_error_code = 0;
    int                                 timeout_count = 0;
    bool                                m_is_in_sending_mode{ false };
    bool                                m_is_rename_mode{ false };
    bool                                enable_prepare_mode{ true };
    // Pull-mode printers (Moonraker/Creality) publish no status until asked, so the
    // dialog requests their filament data once per opening instead of waiting for a push.
    bool                                m_pull_filament_pending{ false };
    bool                                m_export_3mf_cancel{ false };
    bool                                m_is_canceled{ false };
    std::string                         m_print_error_msg;
    std::string                         m_print_error_extra;
    std::string                         m_print_info;
    std::string                         m_printer_last_select;
    wxString                            m_current_project_name;

    TextInput*                          m_rename_input{ nullptr };
    wxSimplebook*                       m_rename_switch_panel{ nullptr };
    Plater*                             m_plater{ nullptr };
    ThumbnailPanel*                     m_thumbnailPanel{ nullptr };
    ComboBox*                           m_comboBox_printer{ nullptr };
    wxStaticBitmap*                     m_img_time{ nullptr };      // ORCA for DPI change
    wxStaticBitmap*                     m_img_weight{ nullptr };    // ORCA
    wxStaticBitmap*                     m_img_completed{ nullptr }; // ORCA
    Button*                             m_rename_button{ nullptr };
    Button*                             m_button_refresh{ nullptr };
    Button*                             m_button_ensure{ nullptr };
    wxPanel*                            m_scrollable_region;
    wxPanel*                            m_panel_sending{ nullptr };
    wxPanel*                            m_panel_prepare{ nullptr };
    wxPanel*                            m_panel_finish{ nullptr };
    wxPanel*                            m_line_top{ nullptr };
    wxPanel*                            m_panel_image{ nullptr };
    wxPanel*                            m_rename_normal_panel{ nullptr };
    wxBoxSizer*                         m_storage_sizer{ nullptr };
    wxPanel*                            m_storage_panel{ nullptr };
    wxPanel *                           m_connecting_panel{nullptr};
    wxSimplebook*                       m_simplebook{ nullptr };
    wxStaticText*                       m_statictext_finish{ nullptr };
    wxStaticText*                       m_statictext_printer_msg{ nullptr };
    wxStaticText *                      m_connecting_printer_msg{nullptr};
    wxStaticText*                       m_rename_text{ nullptr };
    wxStaticText*                       m_stext_time{ nullptr };
    wxStaticText*                       m_stext_weight{ nullptr };
    Label*                              m_st_txt_error_code{ nullptr };
    Label*                              m_st_txt_error_desc{ nullptr };
    Label*                              m_st_txt_extra_info{ nullptr };
    HyperLink*                          m_link_network_state{ nullptr };
    StateColor                          btn_bg_enable;
    wxBoxSizer*                         rename_sizer_v{ nullptr };
    wxBoxSizer*                         rename_sizer_h{ nullptr };
    wxBoxSizer*                         sizer_thumbnail;
    wxBoxSizer*                         m_sizer_scrollable_region;
    wxBoxSizer*                         m_sizer_main;
    PrintDialogStatus                   m_print_status{ PrintStatusInit };
    AnimaIcon *                         m_animaicon{nullptr};

    std::vector<wxString>               m_bedtype_list;
    std::map<std::string, ::CheckBox*>  m_checkbox_list;
    std::vector<MachineObject*>         m_list;
    wxColour                            m_colour_def_color{ wxColour(255, 255, 255) };
    wxColour                            m_colour_bold_color{ wxColour(38, 46, 48) };
    wxTimer*                            m_refresh_timer{ nullptr };
    std::shared_ptr<BBLStatusBarSend>   m_status_bar;
    std::unique_ptr<Worker>             m_worker;
    wxScrolledWindow                   *m_sw_print_failed_info{nullptr};
    std::shared_ptr<int>                m_token = std::make_shared<int>(0);
    std::vector<RadioBox *>             m_storage_radioBox;
    std::string                         m_selected_storage;
    std::shared_ptr<IPrinterUploadSession> m_upload_session;
    std::weak_ptr<IPrinterAgent>         m_upload_agent;
    std::string                         m_upload_dev_id;
    std::uint64_t                       m_upload_generation = 0;
    std::uint64_t                       m_upload_epoch = 0;
    UploadDiscoveryState                m_upload_discovery = UploadDiscoveryState::Idle;
    PrinterUploadFailureAction          m_upload_failure_action = PrinterUploadFailureAction::Stop;
    std::string                         m_upload_discovery_message;
    std::vector<UploadDestination>      m_upload_destinations;
    std::string                         m_sending_dev_id;
    std::uint64_t                       m_sending_generation = 0;
    std::weak_ptr<IPrinterAgent>        m_sending_agent;
    std::string                         m_sending_storage;
    std::uint64_t                       m_sending_epoch = 0;
    bool                                m_sending_upload = false;

public:
    enum {
        SUCCESS                  = 0,
        CONTINUE                 = 1,
        ERROR_JSON               = 2,
        ERROR_PIPE               = 3,
        ERROR_CANCEL             = 4,
        ERROR_RES_BUSY           = 5,
        ERROR_TIME_OUT           = 6,
        FILE_NO_EXIST            = 10,
        FILE_NAME_INVALID        = 11,
        FILE_SIZE_ERR            = 12,
        FILE_OPEN_ERR            = 13,
        FILE_READ_WRITE_ERR      = 14,
        FILE_CHECK_ERR           = 15,
        FILE_TYPE_ERR            = 16,
        STORAGE_UNAVAILABLE      = 17,
        API_VERSION_UNSUPPORT    = 18,
        FILE_EXIST               = 19,
        STORAGE_SPACE_NOT_ENOUGH = 20,
        FILE_CREATE_ERR          = 21,
        FILE_WRITE_ERR           = 22,
        MD5_COMPARE_ERR          = 23,
        FILE_RENAME_ERR          = 24,
        SEND_ERR                 = 25,
};

private:
    wxDateTime                          m_last_refresh_time;

public:
    SendToPrinterDialog(Plater *plater = nullptr);
    ~SendToPrinterDialog();

    bool Show(bool show) override;
    bool is_timeout();
    void on_rename_click(wxCommandEvent& event);
    void on_rename_enter();
    void stripWhiteSpace(std::string& str);
    void prepare_mode();
    void sending_mode();
    void reset_timeout();
    void update_user_printer();
    void update_show_status();
    void prepare(int print_plate_idx);
    void check_focus(wxWindow* window);
    void check_fcous_state(wxWindow* window);
    void update_priner_status_msg(wxString msg, bool is_warning = false);
    void update_print_status_msg(wxString msg, bool is_warning = false, bool is_printer = true);
    void update_printer_combobox(wxCommandEvent& event);
    void on_cancel(wxCloseEvent& event);
    void on_ok(wxCommandEvent& event);
    void clear_ip_address_config(wxCommandEvent& e);
    void on_refresh(wxCommandEvent& event);
    void on_print_job_cancel(wxCommandEvent& evt);
    void set_default();
    void on_timer(wxTimerEvent& event);
    void on_selection_changed(wxCommandEvent& event);
    void Enable_Refresh_Button(bool en);
    void show_status(PrintDialogStatus status, std::vector<wxString> params = std::vector<wxString>());
    void Enable_Send_Button(bool en);
    void on_dpi_changed(const wxRect& suggested_rect) override;
    void update_user_machine_list();
    void show_print_failed_info(bool show, int code = 0, wxString description = wxEmptyString, wxString extra = wxEmptyString);
    void update_print_error_info(int code, std::string msg, std::string extra);
    void on_change_color_mode() { wxGetApp().UpdateDlgDarkUI(this); }
    void update_storage_list(const std::vector<UploadDestination>& destinations);

    wxString format_text(wxString& m_msg);

private:
    void cancel_upload_session();
    void apply_upload_storage_discovery(const PrinterUploadStorageList& result, const std::string& dev_id,
                                        const std::weak_ptr<IPrinterAgent>& weak_agent,
                                        std::uint64_t generation, std::uint64_t epoch);
    void recover_from_sending_target_change();
    void abort_sending_to_prepare(const wxString& message);
    void refresh_storage_list(const MachineObject* obj);
    void rebuild_storage_controls();
    bool selected_upload_storage_available(const MachineObject* obj, const std::string& storage, bool refresh_ui);
    void Reset();
};


wxDECLARE_EVENT(EVT_CLEAR_IPADDRESS, wxCommandEvent);
}
}

#endif
