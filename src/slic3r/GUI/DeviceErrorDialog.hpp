#pragma once

#include <string>
#include <map>
#include <unordered_set>
#include <atomic>
#include <cstdint>
#include <memory>
#include <wx/gdicmn.h>
#include <vector>
#include <wx/sizer.h>
#include <wx/dialog.h>
#include <wx/statbmp.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/webrequest.h>

#include "DeviceErrorText.hpp"
#include "GUI_Utils.hpp"
#include "Widgets/StateColor.hpp"
#include <nlohmann/json.hpp>

class wxBoxSizer;
class wxScrolledWindow;
class wxStaticBitmap;
class wxTimer;
class wxTimerEvent;
class wxWindow;

class Label;
class Button;

namespace Slic3r {

class MachineObject;//Previous definitions

namespace GUI {

class DeviceErrorDialog : public DPIDialog
{
public:
    enum ActionButton : int {
        RESUME_PRINTING = 2,
        RESUME_PRINTING_DEFECTS = 3,
        RESUME_PRINTING_PROBELM_SOLVED = 4,
        STOP_PRINTING = 5,
        CHECK_ASSISTANT = 6,
        FILAMENT_EXTRUDED = 7,
        RETRY_FILAMENT_EXTRUDED = 8,
        CONTINUE = 9,
        LOAD_VIRTUAL_TRAY = 10,
        OK_BUTTON = 11,
        FILAMENT_LOAD_RESUME = 12,
        JUMP_TO_LIVEVIEW,

        NO_REMINDER_NEXT_TIME = 23,
        REFRESH_NOZZLE = 24,
        IGNORE_NO_REMINDER_NEXT_TIME = 25,
        //LOAD_FILAMENT = 26*/
        IGNORE_RESUME = 27,
        PROBLEM_SOLVED_RESUME = 28,
        TURN_OFF_FIRE_ALARM = 29,

        RETRY_PROBLEM_SOLVED = 34,
        STOP_DRYING = 35,
        CANCEL = 37,
        REMOVE_CLOSE_BTN = 39, // special case, do not show close button
        PROCEED = 41,
        OK_JUMP_RACK = 49,
        ABORT = 51,
        DISABLE_PURIFICATION = 54,
        DONT_REMIND_NEXT_TIME = 57,

        ERROR_BUTTON_COUNT,

        // old error code to pseudo action
        DBL_CHECK_CANCEL = 10000,
        DBL_CHECK_DONE = 10001,
        DBL_CHECK_RETRY = 10002,
        DBL_CHECK_RESUME = 10003,
        DBL_CHECK_OK = 10004,
    };
    /* action params json */
    nlohmann::json m_action_json;

public:
    DeviceErrorDialog(MachineObject* obj,
                      wxWindow* parent,
                      wxWindowID  id = wxID_ANY,
                      const wxString& title = wxEmptyString,
                      const wxPoint& pos = wxDefaultPosition,
                      const wxSize& size = wxDefaultSize,
                      long  style = wxCLOSE_BOX | wxCAPTION);
    ~DeviceErrorDialog();

public:
    wxString show_error_code(uint32_t error_code);
    // Show an error whose identity is not a numeric code. The dialog is
    // informational: no printer command can acknowledge it.
    wxString show_error_identity(const std::string& identity);
    // A numeric identity keeps the catalogue's actions exactly as before. A raw
    // identity keeps only navigation/dismissal actions, drops the remove-close
    // marker and always leaves a safe dismissal. Pure so it can be tested without
    // constructing the dialog.
    static std::vector<int> filter_actions_for_identity(const std::vector<int>& actions,
                                                        bool numeric_identity);
    // True only while a status dialog's displayed numeric code still matches the
    // machine's current numeric error and no raw identity has replaced it.
    static bool displayed_identity_matches(uint32_t displayed_code, bool numeric_identity,
                                           const std::string& current_raw, uint32_t current_code);
    // Recompute the current diagnostic with the same presentation as
    // show_error_code(), but without Show()/Raise(), so a dismissed dialog
    // stays dismissed.
    wxString update_opcp_message(uint32_t error_code);
    wxString update_opcp_message(const std::string& identity);
    // Invalidate any in-flight snapshot request before the owner destroys the dialog.
    void prepare_for_destroy();
    // A failed command or upgrade reply shares this dialog with the printer's
    // status error. Command is the default so those callers keep their existing
    // behavior; the status panel selects Status explicitly.
    void set_error_origin(DeviceErrorOrigin origin) { m_origin = origin; }
    // Command and upgrade errors are identified by err_code, but a distinct errno is
    // still the request outcome; show it as supplementary text in the same dialog.
    void set_command_detail(const std::string& detail) { m_command_detail = detail; }
    void     set_action_json(const nlohmann::json &action_json) { m_action_json = action_json; }

protected:
    void init_button_list();
    void init_button(ActionButton style, wxString buton_text);

    wxString parse_error_level(uint32_t error_code);

    // Resolve the identity and render it. Returns false when the catalogue suppresses
    // the dialog; error_msg is then empty and the caller must not show anything.
    bool render_error_contents(uint32_t error_code, const std::string& identity,
                               bool numeric_identity, wxString& error_msg);
    wxString show_error_contents(uint32_t error_code, const std::string& identity,
                                 bool numeric_identity);
    // A status dialog may send only while its displayed numeric identity still
    // matches the machine. Command dialogs remain independent, as before.
    bool can_send_printer_command() const;

    void update_contents(const wxString& title, const wxString& text, const wxString& error_code,const wxString& image_url, const std::vector<int>& btns);

    void on_button_click(ActionButton btn_id);
    void on_webrequest_state(wxWebRequestEvent& evt);
    void on_request_timeout(wxTimerEvent& event);
    void clear_request_timer();
    wxBitmap make_placeholder_image(const wxString& text);
    bool get_fail_snapshot_from_cloud();
    bool get_fail_snapshot_from_local(const wxString& image_url);
    void on_dpi_changed(const wxRect& suggested_rect);

private:
    MachineObject* m_obj;

    uint32_t m_error_code = 0;
    // False for a text identity: commands that accept an error code must not be
    // sent with a fabricated zero.
    bool m_has_numeric_code{ true };
    DeviceErrorOrigin m_origin{ DeviceErrorOrigin::Command };
    // Supplementary request-failure text for a command dialog; never combined with
    // the persistent status detail, which belongs to a status error.
    std::string m_command_detail;
    // Whether the dialog's buttons and its closing send the printer anything. An OPCP printer's
    // error-dialog commands answer the fault its status reports alone (OPCP 05, Error dialog), so a
    // dialog its reply raised sends nothing.
    bool sends_commands() const;
    // Tells an OPCP printer which fault the user dismissed (OPCP 05, system.uiop): the dialog's
    // code, not whatever print_error says by now.
    void dismiss_error_dialog();
    std::unordered_set<Button*> m_used_button;

    wxWebRequest web_request;
    wxTimer* m_request_timer{ nullptr };
    std::atomic<bool> m_request_cancelled{ false };
    // UI-thread-only generation counter: bumped on every update_contents() so a cloud
    // snapshot callback from a previous error cannot paint over the current one.
    int m_request_seq{ 0 };
    wxString m_local_img_url;
    // Orca: liveness token for the async cloud snapshot callback (the request has no cancel handle)
    std::shared_ptr<std::atomic_bool> m_alive{ std::make_shared<std::atomic_bool>(true) };
    wxStaticBitmap* m_error_picture;
    Label* m_error_msg_label{ nullptr };
    Label* m_error_code_label{ nullptr };
    wxBoxSizer* m_sizer_main;
    wxBoxSizer* m_sizer_button;
    wxScrolledWindow* m_scroll_area{ nullptr };

    std::map<int, Button*> m_button_list;
    StateColor btn_bg_white;
};
}} // namespace Slic3r::GUI
