#include "DeviceErrorDialog.hpp"
#include "HMS.hpp"
#include "I18N.hpp"

#include "IPrinterAgent.hpp"
#include "Widgets/Button.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "ReleaseNote.hpp"
#include "wxExtensions.hpp"

#include <boost/nowide/utf/utf.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <slic3r/GUI/DeviceErrorText.hpp>
#include <optional>
#include <slic3r/GUI/GUI.hpp>
#include <unordered_set>
#include <string>
#include <wx/gdicmn.h>
#include "slic3r/GUI/GUI_Utils.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include <wx/event.h>
#include <boost/log/trivial.hpp>
#include <wx/image.h>
#include <utility>
#include <vector>
#include "slic3r/GUI/Monitor.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include <wx/mstream.h>
#include <wx/dcmemory.h>
#include <wx/statbmp.h>
#include <wx/string.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/webrequest.h>
#include <wx/timer.h>
#include <wx/toplevel.h>

namespace Slic3r {
namespace GUI
{

namespace {

// Characters that could change how a one-line notification or label renders.
bool is_layout_control(std::uint32_t scalar)
{
    return scalar < 0x20 || scalar == 0x7F || (scalar >= 0x80 && scalar <= 0x9F) || scalar == 0x200E || scalar == 0x200F ||
           (scalar >= 0x202A && scalar <= 0x202E) || (scalar >= 0x2066 && scalar <= 0x2069) || scalar == 0x2028 || scalar == 0x2029;
}

std::string sanitize_opcp_reason(const std::string& reason)
{
    std::string text;
    text.reserve(reason.size() < OPCP_REPLY_REASON_MAX_BYTES ? reason.size() : OPCP_REPLY_REASON_MAX_BYTES);

    using utf8_traits = boost::nowide::utf::utf_traits<char>;

    const char* const begin = reason.data();
    const char* const end   = begin + reason.size();
    const char* position    = begin;
    bool pending_space      = false;
    while (position < end) {
        const char* const sequence_start            = position;
        const boost::nowide::utf::code_point scalar = utf8_traits::decode(position, end);
        if (scalar == boost::nowide::utf::illegal || scalar == boost::nowide::utf::incomplete) {
            // decode may have consumed trailing bytes; recover from the byte after
            // the lead so a malformed sequence cannot swallow the text after it.
            pending_space = true;
            position      = sequence_start + 1;
            continue;
        }

        const std::size_t length = static_cast<std::size_t>(position - sequence_start);
        if (is_layout_control(scalar) || scalar == ' ') {
            pending_space = true;
            continue;
        }

        if (pending_space && !text.empty()) {
            if (text.size() + 1 > OPCP_REPLY_REASON_MAX_BYTES)
                break;
            text.push_back(' ');
        }
        pending_space = false;

        if (text.size() + length > OPCP_REPLY_REASON_MAX_BYTES)
            break;
        text.append(sequence_start, length);
    }
    return text;
}

std::string escape_label_ampersands(const std::string& text)
{
    std::string escaped;
    escaped.reserve(text.size());
    for (const char character : text) {
        escaped.push_back(character);
        if (character == '&')
            escaped.push_back('&');
    }
    return escaped;
}

} // namespace

std::string append_opcp_reply_reason(const std::string& command_text, const nlohmann::json& reply, bool for_notification)
{
    if (!reply.is_object())
        return command_text;

    const auto reason_it = reply.find("reason");
    if (reason_it == reply.end() || !reason_it->is_string())
        return command_text;

    std::string reason = sanitize_opcp_reason(reason_it->get<std::string>());
    if (reason.empty())
        return command_text;

    // MsgDialog selects the HTML branch from the whole notification. The newline
    // inserted below cannot join a tag across the two parts. Keep this predicate
    // in sync with add_msg_content()'s msg.Contains("<tr>") check.
    const bool html_branch = command_text.find("<tr>") != std::string::npos || reason.find("<tr>") != std::string::npos;
    if (for_notification && !html_branch)
        reason = escape_label_ampersands(reason);

    if (command_text.empty())
        return reason;
    return command_text + '\n' + reason;
}

ComposedErrorText compose_device_error_text(const std::optional<std::string>& catalogue_message,
                                            const std::string& status_text,
                                            DeviceErrorOrigin origin,
                                            const std::string& full_code)
{
    if (catalogue_message.has_value() && catalogue_message->empty())
        return { {}, true };

    std::string message;
    if (catalogue_message.has_value()) {
        message = *catalogue_message;
    } else {
        // TRN: Fallback when no error catalogue has a message for the code, shown with
        // the complete code so it stays identifiable.
        message = Slic3r::format(_u8L("Unknown error: %1%"), full_code);
    }
    if (origin == DeviceErrorOrigin::Status && !status_text.empty()) {
        message += '\n';
        message += status_text;
    }
    return { std::move(message), false };
}

DeviceErrorDialog::DeviceErrorDialog(MachineObject* obj, wxWindow* parent, wxWindowID id, const wxString& title, const wxPoint& pos, const wxSize& size, long style)
    :DPIDialog(parent, id, title, pos, size, style), m_obj(obj)
{
    std::string icon_path = (boost::format("%1%/images/OrcaSlicerTitle.ico") % resources_dir()).str();
    SetIcon(wxIcon(encode_path(icon_path.c_str()), wxBITMAP_TYPE_ICO));
    SetBackgroundColour(*wxWHITE);

    SetTitle(_L("Error"));

    auto        m_line_top = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(350), 1));
    m_line_top->SetBackgroundColour(wxColour(166, 169, 170));

    m_scroll_area = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    m_scroll_area->SetScrollRate(0, FromDIP(20));
    m_scroll_area->SetBackgroundColour(*wxWHITE);
    m_scroll_area->SetMinSize(wxSize(FromDIP(320), FromDIP(250)));

    wxBoxSizer* text_sizer = new wxBoxSizer(wxVERTICAL);

    m_error_msg_label = new Label(m_scroll_area, wxEmptyString, LB_AUTO_WRAP);
    m_error_picture = new wxStaticBitmap(m_scroll_area, wxID_ANY, wxBitmap(), wxDefaultPosition, wxSize(FromDIP(300), FromDIP(180)));

    //Label* dev_name = new Label(m_scroll_area, wxString::FromUTF8(obj->dev_name) + ":", LB_AUTO_WRAP);
    //dev_name->SetMaxSize(wxSize(FromDIP(300), -1));
    //dev_name->SetMinSize(wxSize(FromDIP(300), -1));
    //dev_name->Wrap(FromDIP(300));
    //text_sizer->Add(dev_name, 0, wxALIGN_CENTER, FromDIP(5));
    //text_sizer->AddSpacer(5);
    text_sizer->Add(m_error_picture, 0, wxALIGN_CENTER, FromDIP(5));
    text_sizer->AddSpacer(10);
    text_sizer->Add(m_error_msg_label, 0, wxALIGN_CENTER, FromDIP(5));

    m_error_code_label = new Label(m_scroll_area, wxEmptyString, LB_AUTO_WRAP);
    text_sizer->AddSpacer(5);
    text_sizer->Add(m_error_code_label, 0, wxALIGN_CENTER, FromDIP(5));
    m_scroll_area->SetSizer(text_sizer);

    auto bottom_sizer = new wxBoxSizer(wxVERTICAL);
    m_sizer_button = new wxBoxSizer(wxVERTICAL);
    bottom_sizer->Add(m_sizer_button, 0, wxEXPAND | wxRIGHT | wxLEFT, 0);

    wxBoxSizer* m_center_sizer = new wxBoxSizer(wxVERTICAL);
    m_center_sizer->Add(0, 0, 1, wxTOP, FromDIP(5));
    m_center_sizer->Add(m_scroll_area, 0, wxEXPAND | wxRIGHT | wxLEFT, FromDIP(15));
    m_center_sizer->Add(bottom_sizer, 0, wxEXPAND | wxRIGHT | wxLEFT, FromDIP(20));
    m_center_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));

    m_sizer_main = new wxBoxSizer(wxVERTICAL);
    m_sizer_main->Add(m_line_top, 0, wxEXPAND, 0);
    m_sizer_main->Add(0, 0, 0, wxTOP, FromDIP(5));
    m_sizer_main->Add(m_center_sizer, 0, wxBOTTOM | wxEXPAND, FromDIP(5));

    SetSizer(m_sizer_main);
    Layout();
    m_sizer_main->Fit(this);

    init_button_list();

    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);

    Bind(wxEVT_WEBREQUEST_STATE, &DeviceErrorDialog::on_webrequest_state, this);
    // Closing the dialog closes the printer's own.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &e){
        // Closing the dialog closes the printer's own; the dialog decides whether
        // the error it still represents may be acknowledged.
        dismiss_error_dialog();
        e.Skip();
    });

    m_request_timer = new wxTimer(this);
    Bind(wxEVT_TIMER, &DeviceErrorDialog::on_request_timeout, this, m_request_timer->GetId());
}

DeviceErrorDialog::~DeviceErrorDialog()
{
    // Orca: invalidate any in-flight cloud snapshot callback (the request has no cancel handle)
    *m_alive = false;

    if (m_request_timer) {
        m_request_timer->Stop();
        delete m_request_timer;
        m_request_timer = nullptr;
    }

    if (web_request.IsOk() && web_request.GetState() == wxWebRequest::State_Active)
    {
        BOOST_LOG_TRIVIAL(info) << "web_request: cancelled";
        web_request.Cancel();
    }
    m_error_picture->SetBitmap(wxBitmap());
}

void DeviceErrorDialog::prepare_for_destroy()
{
    *m_alive = false;
    ++m_request_seq;
    m_request_cancelled.store(true);
    clear_request_timer();
    if (web_request.IsOk() && web_request.GetState() == wxWebRequest::State_Active)
        web_request.Cancel();
}

void DeviceErrorDialog::on_webrequest_state(wxWebRequestEvent& evt)
{
    BOOST_LOG_TRIVIAL(trace) << "monitor: monitor_panel web request state = " << evt.GetState();

    // A local/HTTP illustration resolved (or the cloud path fell back to it): stop the watchdog.
    m_request_cancelled.store(true);
    clear_request_timer();

    switch (evt.GetState())
    {
    case wxWebRequest::State_Completed:
    {
        wxImage img(*evt.GetResponse().GetStream());
        wxImage resize_img = img.Scale(FromDIP(320), FromDIP(180), wxIMAGE_QUALITY_HIGH);
        wxBitmap error_prompt_pic = resize_img;
        m_error_picture->SetBitmap(error_prompt_pic);
        Layout();
        Fit();

        break;
    }
    case wxWebRequest::State_Failed:
    case wxWebRequest::State_Cancelled:
    case wxWebRequest::State_Unauthorized:
    {
        m_error_picture->SetBitmap(make_placeholder_image(_L("Network unavailable")));
        Layout();
        Fit();
        break;
    }
    case wxWebRequest::State_Active:
    case wxWebRequest::State_Idle: break;
    default: break;
    }
}

void DeviceErrorDialog::on_request_timeout(wxTimerEvent& event)
{
    if (m_request_cancelled.load()) { return; }
    // Same fallback order as the cloud callback: local/HTTP illustration first, placeholder last.
    if (!get_fail_snapshot_from_local(m_local_img_url)) {
        m_error_picture->SetBitmap(make_placeholder_image(_L("Network unavailable")));
    }
    Layout();
    Fit();
}

void DeviceErrorDialog::clear_request_timer()
{
    if (m_request_timer && m_request_timer->IsRunning()) {
        m_request_timer->Stop();
    }
}

wxBitmap DeviceErrorDialog::make_placeholder_image(const wxString& text)
{
    const int w = FromDIP(320);
    const int h = FromDIP(180);

    wxBitmap bmp(wxSize(w, h));
    wxMemoryDC dc(bmp);
    dc.SetBackground(wxBrush(wxColour(238, 238, 238)));
    dc.Clear();

    ScalableBitmap icon = ScalableBitmap(this, "dev_hms_diag_loading", 80);
    wxBitmap icon_bmp = icon.bmp();
    if (icon_bmp.IsOk()) {
        int ix = (w - icon_bmp.GetWidth()) / 2;
        int iy = (h - icon_bmp.GetHeight()) / 3;
        dc.DrawBitmap(icon_bmp, ix, iy, true);
    }

    dc.SetTextForeground(wxColour(158, 158, 158));
    dc.SetFont(Label::Body_14);
    wxSize txtSize = dc.GetTextExtent(text);
    int tx = (w - txtSize.GetWidth()) / 2;
    int ty = h - txtSize.GetHeight() - FromDIP(45);
    dc.DrawText(text, tx, ty);

    dc.SelectObject(wxNullBitmap);
    return bmp;
}

bool DeviceErrorDialog::get_fail_snapshot_from_cloud()
{
    if (!m_obj || m_obj->m_print_error_img_id.empty()) { return false; }

    // Orca: the captured frame belongs to the device, so ask the device's owning agent rather
    // than the selected global agent. An agent without the capability returns its unsupported
    // default, and the caller falls back to the local illustration.
    std::shared_ptr<IPrinterAgent> agent = NetworkAgentFactory::find_cached_printer_agent(m_obj->printer_agent_id);
    if (!agent) { return false; }

    // Orca: the cloud request has no cancel handle, so guard the callback against dialog
    // destruction with a liveness token (m_alive, cleared in the dtor) and marshal onto the UI
    // thread via the always-valid app handler instead of this->CallAfter. The raw bytes are
    // decoded on the UI thread so no wxImage (non-atomic refcount) is shared across threads.
    // m_request_seq guards against a callback from a previous error painting over the
    // current one when the dialog is reused by a later show_error_code().
    auto alive = m_alive;
    const int seq = m_request_seq;
    int ret = agent->get_hms_snapshot(m_obj->get_dev_id(), m_obj->m_print_error_img_id,
        [this, alive, seq](std::string body, int status) {
            if (!alive->load()) { return; }
            wxGetApp().CallAfter([this, alive, seq, body = std::move(body), status]() {
                if (!alive->load()) { return; }
                if (seq != m_request_seq) { return; }
                m_request_cancelled.store(true);
                clear_request_timer();

                wxImage image;
                bool ok = false;
                if (status == 200) {
                    wxMemoryInputStream stream(body.data(), body.size());
                    ok = image.LoadFile(stream, wxBITMAP_TYPE_ANY);
                    if (!ok) { BOOST_LOG_TRIVIAL(error) << "get_fail_snapshot_from_cloud: failed to resolve stream"; }
                } else {
                    BOOST_LOG_TRIVIAL(error) << "get_fail_snapshot_from_cloud: status = " << status;
                }

                if (ok) {
                    wxImage resize_img = image.Scale(FromDIP(320), FromDIP(180), wxIMAGE_QUALITY_HIGH);
                    m_error_picture->SetBitmap(wxBitmap(resize_img));
                } else if (!get_fail_snapshot_from_local(m_local_img_url)) {
                    m_error_picture->SetBitmap(make_placeholder_image(_L("Network unavailable")));
                }
                Layout();
                Fit();
            });
        });

    return ret == 0; // dispatched; the frame arrives later via the callback
}

bool DeviceErrorDialog::get_fail_snapshot_from_local(const wxString& image_url)
{
    if (image_url.empty()) { return false; }

    const wxImage& img = wxGetApp().get_hms_query()->query_image_from_local(HMSQuery::context_for(m_obj), image_url);
    if (!img.IsOk()) {
        const bool allow_network = m_obj && HMSQuery::context_for(m_obj).allow_network;
        if (allow_network && is_http_url(image_url.utf8_string())) {
            web_request = wxWebSession::GetDefault().CreateRequest(this, image_url);
            BOOST_LOG_TRIVIAL(trace) << "monitor: create new webrequest, state = " << web_request.GetState();
            if (web_request.GetState() == wxWebRequest::State_Idle) web_request.Start();
            BOOST_LOG_TRIVIAL(trace) << "monitor: start new webrequest, state = " << web_request.GetState();
        } else {
            return false;
        }
    } else {
        m_request_cancelled.store(true);
        clear_request_timer();
        const wxImage& resize_img = img.Scale(FromDIP(320), FromDIP(180), wxIMAGE_QUALITY_HIGH);
        m_error_picture->SetBitmap(wxBitmap(resize_img));
    }
    return true;
}

void DeviceErrorDialog::init_button(ActionButton style, wxString buton_text)
{
    if (btn_bg_white.count() == 0)
    {
        btn_bg_white = StateColor(std::pair<wxColour, int>(wxColour(206, 206, 206), StateColor::Pressed),
                                  std::pair<wxColour, int>(wxColour(238, 238, 238), StateColor::Hovered),
                                  std::pair<wxColour, int>(*wxWHITE, StateColor::Normal));
    }

    Button* print_error_button = new Button(this, buton_text);
    print_error_button->SetBackgroundColor(btn_bg_white);
    print_error_button->SetBorderColor(wxColour(38, 46, 48));
    print_error_button->SetFont(Label::Body_14);
    print_error_button->SetSize(wxSize(FromDIP(300), FromDIP(30)));
    print_error_button->SetMinSize(wxSize(FromDIP(300), FromDIP(30)));
    print_error_button->SetMaxSize(wxSize(-1, FromDIP(30)));
    print_error_button->SetCornerRadius(FromDIP(5));
    print_error_button->Hide();
    m_button_list[style] = print_error_button;
    m_button_list[style]->Bind(wxEVT_LEFT_DOWN, [this, style](wxMouseEvent& e)
        {
            this->on_button_click(style);
            e.Skip();
        });
}

void DeviceErrorDialog::init_button_list()
{
    init_button(RESUME_PRINTING, _L("Resume Printing"));
    init_button(RESUME_PRINTING_DEFECTS, _L("Resume (defects acceptable)"));
    init_button(RESUME_PRINTING_PROBELM_SOLVED, _L("Resume (problem solved)"));
    init_button(STOP_PRINTING, _L("Stop Printing"));// pop up recheck dialog?
    init_button(CHECK_ASSISTANT, _L("Check Assistant"));
    init_button(FILAMENT_EXTRUDED, _L("Filament Extruded, Continue"));
    init_button(RETRY_FILAMENT_EXTRUDED, _L("Not Extruded Yet, Retry"));
    init_button(CONTINUE, _L("Finished, Continue"));
    init_button(LOAD_VIRTUAL_TRAY, _L("Load"));
    init_button(OK_BUTTON, _L("OK"));
    init_button(FILAMENT_LOAD_RESUME, _L("Filament Loaded, Resume"));
    init_button(JUMP_TO_LIVEVIEW, _L("View Liveview"));
    init_button(NO_REMINDER_NEXT_TIME, _L("No Reminder Next Time"));
    init_button(REFRESH_NOZZLE, _L("Recheck"));
    init_button(IGNORE_NO_REMINDER_NEXT_TIME, _L("Ignore. Don't Remind Next Time"));
    init_button(IGNORE_RESUME, _L("Ignore this and Resume"));
    init_button(PROBLEM_SOLVED_RESUME, _L("Problem Solved and Resume"));
    init_button(TURN_OFF_FIRE_ALARM, _L("Got it, Turn off the Fire Alarm."));
    init_button(RETRY_PROBLEM_SOLVED, _L("Retry (problem solved)"));
    init_button(CANCEL, _L("Cancel"));
    init_button(STOP_DRYING, _L("Stop Drying"));
    init_button(PROCEED, _L("Proceed"));
    init_button(OK_JUMP_RACK, _L("OK"));
    init_button(ABORT, _L("Abort"));
    init_button(DISABLE_PURIFICATION, _L("Disable Purification for This Print"));
    init_button(DONT_REMIND_NEXT_TIME, _L("Don't Remind Me"));
    init_button(DBL_CHECK_CANCEL, _L("Cancel"));
    init_button(DBL_CHECK_DONE, _L("Done"));
    init_button(DBL_CHECK_RETRY, _L("Retry"));
    init_button(DBL_CHECK_RESUME, _L("Resume"));
    init_button(DBL_CHECK_OK, _L("Confirm"));
}

void DeviceErrorDialog::on_dpi_changed(const wxRect& suggested_rect)
{
    for (auto used_button : m_used_button) { used_button->Rescale();}
    wxGetApp().UpdateDlgDarkUI(this);
    Refresh();
}

wxString DeviceErrorDialog::parse_error_level(uint32_t error_code)
{
    int level = (error_code & 0x0000F000) >> 12;
    switch (level) {
    case 0x4: return _L("Error");
    case 0x8: return _L("Warning");
    case 0xC: return _L("Info");
    default: return _L("Unknown");
    }
}

std::vector<int> DeviceErrorDialog::filter_actions_for_identity(const std::vector<int>& actions,
                                                                bool numeric_identity)
{
    if (numeric_identity)
        return actions;

    const auto is_navigation = [](int id) {
        return id == CHECK_ASSISTANT || id == JUMP_TO_LIVEVIEW || id == OK_JUMP_RACK;
    };
    const auto is_dismiss = [](int id) {
        return id == CANCEL || id == DBL_CHECK_CANCEL || id == OK_JUMP_RACK;
    };

    std::vector<int> filtered;
    bool             has_dismiss = false;
    for (int id : actions) {
        // The remove-close marker would hide the only dismissal a raw identity
        // can offer. OK_BUTTON is re-added below as a plain dismissal.
        if (id == REMOVE_CLOSE_BTN || id == OK_BUTTON)
            continue;
        if (is_navigation(id) || is_dismiss(id)) {
            filtered.push_back(id);
            has_dismiss = has_dismiss || is_dismiss(id);
        }
    }
    if (!has_dismiss)
        filtered.push_back(OK_BUTTON);
    return filtered;
}

bool DeviceErrorDialog::displayed_identity_matches(uint32_t displayed_code, bool numeric_identity,
                                                   const std::string& current_raw, uint32_t current_code)
{
    return numeric_identity && displayed_code != 0 && current_raw.empty() &&
           current_code == displayed_code;
}

bool DeviceErrorDialog::can_send_printer_command() const
{
    if (!m_obj || !m_has_numeric_code)
        return false;
    // A command dialog describes its own reply; a Bambu command dialog must keep
    // answering for that reply regardless of the printer's current status error.
    // An OPCP reply dialog sends nothing: its dialog commands answer the fault
    // the printer's status reports alone (OPCP 05, Error dialog).
    if (m_origin != DeviceErrorOrigin::Status)
        return !m_obj->is_opcp();
    // A status dialog may answer only the fault it still represents: a numeric
    // error that is still current and still a fault.
    return displayed_identity_matches(m_error_code, m_has_numeric_code,
                                      m_obj->m_print_error_raw, m_obj->print_error) &&
           m_obj->print_error_is_fault();
}

bool DeviceErrorDialog::render_error_contents(uint32_t error_code, const std::string& identity,
                                              bool numeric_identity, wxString& error_msg)
{
    if (!m_obj)
        return false;

    const bool bbl = m_obj->printer_agent_id == BBL_PRINTER_AGENT_ID;
    const std::string code = numeric_identity
        ? wxString::Format("%08X", static_cast<unsigned>(error_code)).ToStdString()
        : identity;
    const ErrorLookupContext context = HMSQuery::context_for(m_obj);
    HMSQuery* query = wxGetApp().get_hms_query();
    if (!query)
        return false;

    // The owning agent gets first refusal for a text identity too; the shared
    // unknown-error fallback covers an identity it does not recognise.
    const PrinterErrorInfo info = query->lookup_error(context, PrinterErrorKind::dialog, code, code);
    if (info.internal)
        return false;

    const std::string       error_str = (numeric_identity && bbl) ? m_obj->get_error_code_str(error_code) : code;
    const ComposedErrorText text      = compose_device_error_text(info.message, m_obj->m_opcp_error_message, m_origin, error_str);
    if (text.suppressed)
        return false;
    error_msg = from_u8(text.message);
    // A command reply can report a device err_code and a distinct request errno. The
    // errno stays supplementary detail in this dialog; it does not replace the entry
    // or the code shown for err_code.
    if (m_origin == DeviceErrorOrigin::Command && !m_command_detail.empty()) {
        error_msg += "\n";
        error_msg += from_u8(m_command_detail);
    }

    const wxString error_level = (numeric_identity && bbl) ? parse_error_level(error_code) : _L("Error");
    const wxString error_image_url = info.image.has_value() ? wxString::FromUTF8(*info.image) : wxString{};
    const std::vector<int> buttons = filter_actions_for_identity(
        info.buttons.value_or(std::vector<int>{}), numeric_identity);

    update_contents(error_level, error_msg, from_u8(error_str), error_image_url, buttons);
    return true;
}

wxString DeviceErrorDialog::show_error_contents(uint32_t error_code, const std::string& identity,
                                                bool numeric_identity)
{
    if (!m_obj)
        return wxEmptyString;

    wxString error_msg;
    if (!render_error_contents(error_code, identity, numeric_identity, error_msg))
        return wxEmptyString;

    wxGetApp().UpdateDlgDarkUI(this);
    Show();
    Raise();

#ifndef __linux__
    // Orca: skip RequestUserAttention on Linux/Wayland (urgency-hint deadlock).
    // On Linux (especially Wayland) RequestUserAttention(wxUSER_ATTENTION_ERROR) maps to
    // gtk_window_set_urgency_hint(TRUE) which can leave the window in an urgent-but-unfocused
    // state — clicks no longer reach any widget in the app and the user has to kill the
    // process to recover. Same root cause as #9874, where SecondaryCheckDialog had its
    // RequestUserAttention call removed for the identical reason.
    this->RequestUserAttention(wxUSER_ATTENTION_ERROR);
#endif

    return error_msg;
}

wxString DeviceErrorDialog::show_error_code(uint32_t error_code)
{
    m_error_code = error_code;
    m_has_numeric_code = true;
    return show_error_contents(error_code, wxString::Format("%08X", static_cast<unsigned>(error_code)).ToStdString(), true);
}

wxString DeviceErrorDialog::show_error_identity(const std::string& identity)
{
    m_error_code = 0;
    m_has_numeric_code = false;
    return show_error_contents(0, identity, false);
}

wxString DeviceErrorDialog::update_opcp_message(uint32_t error_code)
{
    if (!m_obj)
        return wxEmptyString;

    m_error_code = error_code;
    m_has_numeric_code = true;
    // Refresh only the contents; never Show()/Raise() here, so a dialog the user
    // dismissed is not reopened by a supplementary-text change.
    wxString error_msg;
    if (!render_error_contents(error_code, wxString::Format("%08X", static_cast<unsigned>(error_code)).ToStdString(), true, error_msg))
        return wxEmptyString;
    return error_msg;
}

wxString DeviceErrorDialog::update_opcp_message(const std::string& identity)
{
    if (!m_obj)
        return wxEmptyString;

    m_error_code = 0;
    m_has_numeric_code = false;
    wxString error_msg;
    if (!render_error_contents(0, identity, false, error_msg))
        return wxEmptyString;
    return error_msg;
}

void DeviceErrorDialog::update_contents(const wxString& title, const wxString& text, const wxString& error_code, const wxString& image_url, const std::vector<int>& btns)
{
    if (error_code.empty()) { return; }

    /* buttons*/
    {
        m_sizer_button->Clear();
        m_used_button.clear();

        // Show the used buttons
        bool need_remove_close_btn = false;
        std::unordered_set<int> shown_btns;
        for (int button_id : btns)
        {
            need_remove_close_btn |= (button_id == REMOVE_CLOSE_BTN); // special case, do not show close button

            auto iter = m_button_list.find(button_id);
            if (iter != m_button_list.end())
            {
                m_sizer_button->Add(iter->second, 0, wxALL, FromDIP(5));
                iter->second->Show();
                m_used_button.insert(iter->second);
            }
        }

        // Special case, do not show close button
        if (need_remove_close_btn)
        {
            SetWindowStyle(GetWindowStyle() & ~wxCLOSE_BOX);
        }
        else
        {
            SetWindowStyle(GetWindowStyle() | wxCLOSE_BOX);
        }

        // Hide unused buttons
        for (const auto& pair : m_button_list)
        {
            if (m_used_button.count(pair.second) == 0) { pair.second->Hide(); }
        }
    }

    /* image */
    // Orca: tiered image slot — prefer the printer's captured camera frame of the failure
    // (cloud, keyed by m_print_error_img_id), else the local/HTTP HMS illustration, else hide.
    // Reuses m_error_picture + on_webrequest_state (single widget, no second request). The
    // loading placeholder and 10s watchdog are armed only for the async cloud fetch; the local
    // path keeps its existing behavior.
    m_local_img_url = image_url;
    m_request_cancelled.store(false);
    ++m_request_seq; // invalidate any snapshot fetch still in flight for the previous error
    clear_request_timer();
    const bool allow_network = m_obj && HMSQuery::context_for(m_obj).allow_network;

    // The owning agent decides whether it can supply a cloud snapshot. The captured frame
    // belongs to the printer's current status error; a command or upgrade error must not
    // borrow it.
    const bool prefer_cloud_snapshot = m_origin == DeviceErrorOrigin::Status && allow_network;
    if (prefer_cloud_snapshot && get_fail_snapshot_from_cloud())
    {
        m_error_picture->SetBitmap(make_placeholder_image(_L("Loading ...")));
        m_request_timer->StartOnce(10000);
        m_error_picture->Show();
    }
    else if (!image_url.empty() && get_fail_snapshot_from_local(image_url))
    {
        m_error_picture->Show();
    }
    else
    {
        m_error_picture->Hide();
    }

    /* error code*/
    const wxString& show_time = wxDateTime::Now().Format("%H%M%d");
    const wxString& error_code_msg = wxString::Format("[%S %S]", error_code, show_time);
    m_error_code_label->SetMaxSize(wxSize(FromDIP(300), -1));
    m_error_code_label->SetMinSize(wxSize(FromDIP(300), -1));
    m_error_code_label->SetLabelText(error_code_msg);

    /* error message*/
    m_error_msg_label->SetMaxSize(wxSize(FromDIP(300), -1));
    m_error_msg_label->SetMinSize(wxSize(FromDIP(300), -1));
    m_error_msg_label->SetLabelText(text);

    /* dialog title*/
    SetTitle(title);

    /* update layout*/
    {
        m_scroll_area->Layout();
        auto text_size = m_error_msg_label->GetBestSize();
        if (text_size.y < FromDIP(360))
        {
            // Orca: reserve the image area exactly when an image is coming (cloud snapshot,
            // local illustration, or the loading placeholder) - m_error_picture's visibility
            // was decided above, so no blank slot is reserved when neither source is usable.
            if (m_error_picture->IsShown())
            {
                m_scroll_area->SetMinSize(wxSize(FromDIP(320), text_size.y + FromDIP(220)));
            }
            else
            {
                m_scroll_area->SetMinSize(wxSize(FromDIP(320), text_size.y + FromDIP(50)));
            }
        }
        else
        {
            m_scroll_area->SetMinSize(wxSize(FromDIP(320), FromDIP(340)));
        }

        Layout();
        Fit();
        m_scroll_area->FitInside();
    }
};

bool DeviceErrorDialog::sends_commands() const
{
    return !(m_origin == DeviceErrorOrigin::Command && m_obj && m_obj->is_opcp());
}

void DeviceErrorDialog::dismiss_error_dialog()
{
    if (!m_obj || !sends_commands() || !can_send_printer_command())
        return;
    m_obj->command_clean_print_error_uiop(m_obj->is_opcp() ? m_error_code : m_obj->print_error);
}

void DeviceErrorDialog::on_button_click(ActionButton btn_id)
{
    // Keep the informational navigation actions, but send a printer command only
    // for the identity the dialog still represents. A text identity, or a status
    // error that changed while the dialog was open, sends nothing.
    const bool ui_only_action = btn_id == CHECK_ASSISTANT || btn_id == JUMP_TO_LIVEVIEW ||
                                btn_id == OK_JUMP_RACK || btn_id == CANCEL || btn_id == DBL_CHECK_CANCEL;
    if (!ui_only_action && (!sends_commands() || !can_send_printer_command())) {
        Hide();
        return;
    }

    switch (btn_id) {
    case DeviceErrorDialog::RESUME_PRINTING: {
        m_obj->command_hms_resume(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::RESUME_PRINTING_DEFECTS: {
        m_obj->command_hms_resume(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::RESUME_PRINTING_PROBELM_SOLVED: {
        m_obj->command_hms_resume(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::STOP_PRINTING: {
        m_obj->command_hms_stop(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::CHECK_ASSISTANT: {
        if (MonitorPanel* monitor = MonitorPanel::if_built())
            monitor->jump_to_HMS(); // go to assistant page
        break;
    }
    case DeviceErrorDialog::FILAMENT_EXTRUDED: {
        m_obj->command_ams_control("done");
        break;
    }
    case DeviceErrorDialog::RETRY_FILAMENT_EXTRUDED: {
        m_obj->command_ams_control("resume");
        return;// do not hide the dialogs
    }
    case DeviceErrorDialog::CONTINUE: {
        m_obj->command_ams_control("resume");
        break;
    }
    case DeviceErrorDialog::LOAD_VIRTUAL_TRAY: {
        //m_ams_control->SwitchAms(std::to_string(VIRTUAL_TRAY_MAIN_ID));
        //on_ams_load_curr();
        break;/*AP, unknown what it is*/
    }
    case DeviceErrorDialog::OK_BUTTON: {
        m_obj->command_clean_print_error(m_obj->subtask_id_, m_error_code);
        if (m_obj->is_opcp())
            dismiss_error_dialog();
        break;/*do nothing*/
    }
    case DeviceErrorDialog::FILAMENT_LOAD_RESUME: {
        m_obj->command_hms_resume(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::JUMP_TO_LIVEVIEW: {
        Slic3r::GUI::wxGetApp().mainframe->jump_to_monitor();
        if (MonitorPanel* monitor = MonitorPanel::if_built())
            monitor->jump_to_LiveView();
        break;
    }
    case DeviceErrorDialog::NO_REMINDER_NEXT_TIME: {
        m_obj->command_hms_idle_ignore(std::to_string(m_error_code), 0); /*the type is 0, supported by AP*/
        break;
    }
    case DeviceErrorDialog::IGNORE_NO_REMINDER_NEXT_TIME: {
        m_obj->command_hms_ignore(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::IGNORE_RESUME: {
        m_obj->command_hms_ignore(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::PROBLEM_SOLVED_RESUME: {
        m_obj->command_hms_resume(std::to_string(m_error_code), m_obj->job_id_);
        break;
    }
    case DeviceErrorDialog::TURN_OFF_FIRE_ALARM: {
        m_obj->command_stop_buzzer(m_error_code);
        break;
    }
    case DeviceErrorDialog::RETRY_PROBLEM_SOLVED: {
        m_obj->command_ams_control("resume");
        break;
    }
    case DeviceErrorDialog::CANCEL: {
        break;
    }
    case DeviceErrorDialog::STOP_DRYING: {
        m_obj->command_ams_drying_stop();
        break;
    }
    case DeviceErrorDialog::PROCEED: {
        if(!m_action_json.is_null()){
            try{
                m_obj->command_ack_proceed(m_action_json);
            } catch(...){
                BOOST_LOG_TRIVIAL(error) << "DeviceErrorDialog: Action Proceed missing params.";
            }
        }
        break;
    }
    case DeviceErrorDialog::REFRESH_NOZZLE: {
        m_obj->command_refresh_nozzle();
        break;
    }
    case DeviceErrorDialog::OK_JUMP_RACK: {
        Slic3r::GUI::wxGetApp().mainframe->jump_to_monitor();
        if (MonitorPanel* monitor = MonitorPanel::if_built())
            monitor->jump_to_Rack();
        break;
    }
    case DeviceErrorDialog::ABORT: {
        m_obj->command_ams_control("abort");
        break;
    }
    case DeviceErrorDialog::DISABLE_PURIFICATION: {
        m_obj->command_purification_disable();
        break;
    }
    case DeviceErrorDialog::DONT_REMIND_NEXT_TIME: {
        if (!m_action_json.is_null()) {
            m_obj->command_dont_remind_next_time(m_action_json);
        }
        break;
    }
    case DeviceErrorDialog::ERROR_BUTTON_COUNT: break;

    case DeviceErrorDialog::DBL_CHECK_CANCEL: {
        // post EVT_SECONDARY_CHECK_CANCEL
        // no event
        break;
    }
    case DeviceErrorDialog::DBL_CHECK_DONE: {
        // post EVT_SECONDARY_CHECK_DONE
        m_obj->command_ams_control("done");
        break;
    }
    case DeviceErrorDialog::DBL_CHECK_RETRY: {
        // post EVT_SECONDARY_CHECK_RETRY
        wxCommandEvent event(EVT_SECONDARY_CHECK_RETRY);
        wxPostEvent(GetParent(), event);
        break;
    }
    case DeviceErrorDialog::DBL_CHECK_RESUME: {
        // post EVT_SECONDARY_CHECK_RESUME
        wxCommandEvent event(EVT_SECONDARY_CHECK_RESUME);
        wxPostEvent(GetParent(), event);
        break;
    }
    case DeviceErrorDialog::DBL_CHECK_OK: {
        // post EVT_SECONDARY_CHECK_CONFIRM
        m_obj->command_clean_print_error(m_obj->subtask_id_, m_error_code);
        m_obj->command_clean_print_error_uiop(m_error_code);
        break;
    }

    default: break;
    }

    Hide();
}

}
} // namespace Slic3r::GUI
