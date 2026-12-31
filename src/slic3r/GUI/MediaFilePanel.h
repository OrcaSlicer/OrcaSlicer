//
//  MediaFilePanel.h
//  libslic3r_gui
//
//  Created by cmguo on 2021/12/7.
//

#ifndef MediaFilePanel_h
#define MediaFilePanel_h

#include <boost/smart_ptr/shared_ptr.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "DeviceManager.hpp"
#include "GUI_Utils.hpp"
#include "PrePrintChecker.hpp"
#include "wxExtensions.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"

#include <wx/event.h>
#include <string>
#include <wx/frame.h>
#include <wx/panel.h>
#include <wx/string.h>
#include <wx/timer.h>

class Button;
class SwitchButton;
class Label;
class StaticBox;
class TextInput;
class PrinterFileSystem;
class wxCheckBox;
class wxDataViewListCtrl;

namespace Slic3r {

class MachineObject;

namespace GUI {

class ImageGrid;

// Why an OPCP printer cannot print a file from its storage now, in the print dialog's terms, or
// nothing when it can. It refuses as the print dialog does: while a job is loaded or a filament
// change runs, and while the printer reports no usable storage (OPCP 07, Storage state and
// Starting a print).
std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj);

// What the History view's row of `job` shows, column by column: the file, the result, when the job
// started and ended, and how long it printed. A value the printer did not give shows as a dash.
std::vector<wxString> print_history_row(const OPCP::PrintJob& job);

class MediaFilePanel : public wxPanel
{
public:
    MediaFilePanel(wxWindow * parent);

    ~MediaFilePanel();

    void UpdateByObj(MachineObject * obj);

    void SwitchStorage(bool external);

    // Stops the storage file system for a network plugin reload and keeps it stopped until
    // ResumeStorageAfterReload(); late URL answers from before the reload are dropped.
    // Returns false if `deadline` has passed.
    bool SuspendStorageForReload(std::chrono::steady_clock::time_point deadline);
    // Clears the reload suspension and restarts storage only while the panel is shown.
    // Idempotent.
    void ResumeStorageAfterReload();

public:
    void Rescale();

    void SetSelecting(bool selecting);

private:
    void modeChanged(wxCommandEvent & e);

    void on_show_hide(wxShowEvent & e);

    void fetchUrl(boost::weak_ptr<PrinterFileSystem> fs);

    void doAction(size_t index, int action);

    void printStoredFile(size_t index);
    // Asks the user to print the stored file `path`, shown as `name`: a project with several `plates` asks
    // which, one plate or a plain G-code (`plate` 0) asks to go ahead. Then checks the timelapse storage
    // and starts it.
    void confirmStoredPrint(const std::string& path, const wxString& name, int plate, const std::vector<int>& plates);
    // Starts the stored file `path` on the panel's printer: the plate `plate` of a project, or a G-code.
    void sendStoredPrint(const std::string& path, int plate);
    void onPrintCheckTimer(wxTimerEvent& event);

    void updateRoom(MachineObject* obj);

    // The History view of an OPCP printer, beside its videos and models.
    MachineObject* selectedHistoryObject(bool require_delete) const;
    void           showHistoryMessage(const wxString& message);
    void showHistory(bool show);
    void applyHistoryFilters();
    bool readHistoryDates(std::optional<std::int64_t>& since, std::optional<std::int64_t>& until);
    void requestHistory();
    void requestMoreHistory();
    void deleteHistorySelected();
    void deleteHistoryRange();
    void deleteHistoryAll();
    void updateHistory(MachineObject* obj);
    void updateHistoryControls(MachineObject* obj);

    // Shows the OPCP printer's folder bar, New folder and the cards' Move and Delete folder where its
    // model view offers them.
    void updateStorageControls();
    void createFolder();
    void deleteFolder(size_t index);
    void moveFile(size_t index);
    // Sends one change of the printer's storage, files.<`command`>, through `send`; once the printer
    // answers, the list is read again, or the refusal told.
    void changeStorage(const std::string& command, const std::function<int(IPrinterAgent&, PrinterFileChangeFn)>& send);
    void storageChanged(const std::string& command, const std::string& machine, const PrinterFileChange& change);

private:
    ScalableBitmap m_bmp_loading;
    ScalableBitmap m_bmp_failed;
    ScalableBitmap m_bmp_empty;

    ::StaticBox *m_time_panel = nullptr;
    ::Button    *m_button_year = nullptr;
    ::Button    *m_button_month = nullptr;
    ::Button    *m_button_all = nullptr;

    ::StaticBox *   m_type_panel    = nullptr;
    ::Button *      m_button_video   = nullptr;
    ::Button *      m_button_timelapse = nullptr;
    ::Button *      m_button_model = nullptr;

    ::StaticBox *m_manage_panel        = nullptr;
    ::Button *   m_button_delete     = nullptr;
    ::Button *m_button_download = nullptr;
    ::Button *m_button_refresh = nullptr;
    ::Button *m_button_management = nullptr;
    ::Button *m_button_select_all = nullptr;
    ::Label  *m_room_label = nullptr;
    // Whether the user has been told that the printer left files out of the list shown.
    bool      m_truncated_list_told = false;

    ::Button *m_button_history = nullptr;
    wxPanel  *m_history_panel  = nullptr;
    ::Label  *m_history_status = nullptr;
    wxDataViewListCtrl *m_history_list = nullptr;
    bool      m_history_shown = false;
    // The query the view sends, and the jobs whose rows are shown, in row order.
    OPCP::info::PrintHistoryQuery           m_history_query;
    std::vector<std::string>          m_history_job_ids;
    // The printer's history state and update count the view shows.
    MachineObject::PrintHistoryState m_history_view_state   = MachineObject::PrintHistoryState::None;
    int                              m_history_view_updates = -1;
    MachineObject::PrintHistoryDeleteState m_history_delete_view_state   = MachineObject::PrintHistoryDeleteState::None;
    int                                    m_history_delete_view_updates = -1;
    wxString                               m_history_delete_message;
    // The history's search, date range, status and deletion controls.
    ::TextInput*              m_history_filter = nullptr;
    ::TextInput*              m_history_since  = nullptr;
    ::TextInput*              m_history_until  = nullptr;
    ::Button*                 m_history_apply  = nullptr;
    ::Button*                 m_history_more   = nullptr;
    ::Button*                 m_history_delete_selected = nullptr;
    ::Button*                 m_history_delete_range    = nullptr;
    ::Button*                 m_history_delete_all      = nullptr;
    std::vector<wxCheckBox*>  m_history_status_checks;
    std::vector<std::string>  m_history_status_values;

    // The folder of the model view: the folder shown, and the way up.
    ::StaticBox *m_folder_panel      = nullptr;
    ::Button    *m_button_up         = nullptr;
    ::Label     *m_folder_label      = nullptr;
    ::Button    *m_button_new_folder = nullptr;
    // Which optional storage commands the OPCP printer is offered: each is hidden for the session once
    // the printer answers it "unsupported command", and the changes go only over its LAN session.
    bool m_offers_history = false;
    bool m_offers_mkdir   = false;
    bool m_offers_rmdir   = false;
    bool m_offers_move    = false;
    // Ends with the panel, so a storage change answered later finds it gone.
    std::shared_ptr<int> m_token = std::make_shared<int>(0);
    // Identifies the latest asynchronous URL request; invalidated when suspended or superseded.
    std::shared_ptr<int> m_url_request_token;
    // Set while storage is stopped for a network plugin reload.
    bool                 m_storage_suspended = false;

    // A print from storage waiting for the timelapse storage check, or for the deletion of the oldest videos,
    // as the print dialog waits for them.
    static constexpr int kPrintCheckIntervalMs = 100;
    static constexpr int kPrintCheckTimeoutMs  = 5000;
    wxTimer     m_print_check_timer;
    std::string m_print_check_machine;
    std::string m_print_check_path;
    int         m_print_check_plate      = 0;
    // Whether the plates of a project the user asked to print are still being read from the printer.
    bool        m_print_plates_pending   = false;
    bool        m_print_check_deleting   = false;
    int         m_print_check_elapsed_ms = 0;

    ImageGrid * m_image_grid   = nullptr;

    bool m_external = true;

    std::string m_machine;
    std::string m_lan_ip;
    std::string m_lan_user;
    std::string m_lan_passwd;
    std::string m_dev_ver;
    bool        m_lan_mode      = false;
    bool        m_sdcard_exist  = false;
    int         m_local_proto = false;
    int         m_remote_proto = false;
    bool        m_model_download_support = false;
    bool        m_device_busy  = false;
    bool        m_waiting_enable = false;
    bool        m_waiting_support = false;
    // An OPCP printer: its files come through the printer agent.
    bool        m_opcp = false;

    int m_last_mode = 0;
    int m_last_type = 0;
    std::set<int> m_last_errors;

    std::vector<wxWindow*> m_show_hosts;
};


class MediaFileFrame : public DPIFrame
{
public:
    MediaFileFrame(wxWindow * parent);

    MediaFilePanel * filePanel() { return m_panel; }

    virtual void on_dpi_changed(const wxRect& suggested_rect);

private:
    MediaFilePanel* m_panel;
};

}}
#endif /* MediaFilePanel_h */
