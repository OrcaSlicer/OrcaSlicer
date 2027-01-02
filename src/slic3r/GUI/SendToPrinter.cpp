#include "SendToPrinter.hpp"
#include "I18N.hpp"

#include "IPrinterUploadSession.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Thread.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Preview.hpp"
#include "MainFrame.hpp"
#include "format.hpp"
#include "Widgets/ProgressDialog.hpp"
#include "ReleaseNote.hpp"
#include "Widgets/RoundedRectangle.hpp"
#include "Widgets/StaticBox.hpp"
#include "ConnectPrinter.hpp"
#include "Jobs/BoostThreadWorker.hpp"
#include "Jobs/PlaterWorker.hpp"

#include <cstdint>
#include <wx/containr.h>
#include <wx/event.h>
#include <map>
#include <string>
#include "slic3r/GUI/Auxiliary.hpp"
#include "libslic3r/Preset.hpp"
#include <cstddef>
#include <cstring>
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/gdicmn.h>
#include "slic3r/GUI/SelectMachine.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include <vector>
#include "slic3r/GUI/Widgets/AnimaController.hpp"
#include <memory>
#include "slic3r/GUI/BBLStatusBarSend.hpp"
#include "slic3r/GUI/Widgets/HyperLink.hpp"
#include "slic3r/GUI/Widgets/StaticLine.hpp"
#include <wx/chartype.h>
#include <wx/busycursor.h>
#include <boost/log/trivial.hpp>
#include <cassert>
#include <ostream>
#include "slic3r/GUI/PrePrintChecker.hpp"
#include "slic3r/GUI/Jobs/PrintJob.hpp"
#include "slic3r/GUI/Jobs/SendJob.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include <utility>
#include <wx/datetime.h>
#include <wx/arrstr.h>
#include "slic3r/GUI/PartPlate.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include <wx/image.h>
#include <cstdio>
#include <exception>
#include <cmath>
#include <wx/progdlg.h>
#include <wx/clipbrd.h>
#include <wx/dcgraph.h>
#include <miniz.h>
#include <algorithm>
#include <wx/string.h>
#include <wx/wx.h>
#include <wx/toplevel.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/types.h>
#include <wx/timer.h>
#include "BitmapCache.hpp"

#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevConfigUtil.h"
#include "DeviceCore/DevStorage.h"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/PrinterTransport.hpp"
#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;


namespace Slic3r {
namespace GUI {

#define INITIAL_NUMBER_OF_MACHINES 0
#define LIST_REFRESH_INTERVAL 200
#define MACHINE_LIST_REFRESH_INTERVAL 2000

wxDEFINE_EVENT(EVT_UPDATE_USER_MACHINE_LIST, wxCommandEvent);
wxDEFINE_EVENT(EVT_PRINT_JOB_CANCEL, wxCommandEvent);
wxDEFINE_EVENT(EVT_SEND_JOB_SUCCESS, wxCommandEvent);
wxDEFINE_EVENT(EVT_CLEAR_IPADDRESS, wxCommandEvent);

static const std::map<int, std::string> error_messages = {
    {SendToPrinterDialog::ERROR_PIPE, L("Reconnecting the printer, the operation cannot be completed immediately, please try again later.")},
    {SendToPrinterDialog::ERROR_RES_BUSY, L("The device cannot handle more conversations. Please retry later.")},
    {SendToPrinterDialog::ERROR_TIME_OUT, L("Timeout, please try again.")},
    {SendToPrinterDialog::FILE_NO_EXIST, L("File does not exist.")},
    {SendToPrinterDialog::FILE_CHECK_ERR, L("File checksum error. Please retry.")},
    {SendToPrinterDialog::FILE_TYPE_ERR, L("Not supported on the current printer version.")},
    {SendToPrinterDialog::STORAGE_UNAVAILABLE, L("Current firmware does not support file transfer to internal storage.")},
    {SendToPrinterDialog::API_VERSION_UNSUPPORT, L("The firmware version of the printer is too low. Please update the firmware and try again.")},
    {SendToPrinterDialog::FILE_EXIST, L("The file already exists, do you want to replace it?")},
    {SendToPrinterDialog::STORAGE_SPACE_NOT_ENOUGH, L("Insufficient storage space, please clear the space and try again.")},
    {SendToPrinterDialog::FILE_CREATE_ERR, L("File creation failed, please try again.")},
    {SendToPrinterDialog::FILE_WRITE_ERR, L("File write failed, please try again.")},
    {SendToPrinterDialog::MD5_COMPARE_ERR, L("MD5 verification failed, please try again.")},
    {SendToPrinterDialog::FILE_RENAME_ERR, L("File renaming failed, please try again.")},
    {SendToPrinterDialog::SEND_ERR, L("File upload failed, please try again.")}
};

static wxString ParseErrorCode(int errorcde)
{
    auto it = error_messages.find(errorcde);
    if (it != error_messages.end()) { return _L(it->second); }
    return "";
}

// Whether the upload target still names the same live device connection and owning agent.
static bool upload_target_is_current(const std::string& dev_id, const std::weak_ptr<IPrinterAgent>& weak_agent,
                                     std::uint64_t generation)
{
    const auto agent = weak_agent.lock();
    if (!agent || dev_id.empty())
        return false;
    DeviceManager* dev = wxGetApp().getDeviceManager();
    MachineObject* current = dev ? dev->get_my_machine(dev_id) : nullptr;
    if (!current || current->get_dev_id() != dev_id || current->connection_generation() != generation ||
        dev->get_selected_machine() != current)
        return false;
    const std::string agent_id = current->effective_printer_agent_id();
    if (!agent_id.empty() && agent->get_agent_info().id != agent_id)
        return false;
    NetworkAgent* live = wxGetApp().getAgent();
    return live && live->get_printer_agent() == agent;
}

// A destination's kind decides whether it names internal storage; a Primary destination follows the
// printer's live canonical print medium, preserving the unknown-token fallback to removable storage.
bool upload_destination_is_internal(const MachineObject* obj, const PrinterUploadStorage& storage)
{
    switch (storage.kind) {
    case PrinterUploadStorageKind::Internal:
        return true;
    case PrinterUploadStorageKind::Removable:
        return false;
    case PrinterUploadStorageKind::Primary:
        break;
    }
    return obj && obj->GetStorage() && obj->GetStorage()->get_print_medium() == "internal";
}

static bool upload_abnormal_storage_allowed()
{
    return wxGetApp().app_config && wxGetApp().app_config->get("allow_abnormal_storage") == "true";
}

SendUploadStart start_selected_upload(IPrinterUploadSession* session, PrinterTransportContext& context,
                                      bool upload_selected, const std::string& frozen_storage,
                                      bool session_current, bool destination_available,
                                      const std::string& path, const std::string& filename)
{
    if (!upload_selected)
        return SendUploadStart::UseSendJob;
    if (!session || !session_current)
        return SendUploadStart::AbortedTargetChanged;
    if (!frozen_storage.empty() && !destination_available)
        return SendUploadStart::AbortedStorageUnavailable;
    context.upload_storage = frozen_storage;
    if (!session->prepare(context, path, filename))
        return SendUploadStart::AbortedPrepareFailed;
    return SendUploadStart::UploadStarted;
}

bool upload_storage_available(const MachineObject* obj, const PrinterUploadStorage& storage, bool allow_abnormal_storage)
{
    if (!obj || !obj->GetStorage())
        return false;
    const DevStorage* dev_storage = obj->GetStorage();
    const auto        sdcard_state = dev_storage->get_sdcard_state();
    const std::string& medium      = dev_storage->get_print_medium();
    const std::string& removable   = obj->get_storage_removable_state();

    if (upload_destination_is_internal(obj, storage))
        return obj->is_support_internal_storage_print || medium == "internal" ||
               ((medium.empty() || medium == "unknown") &&
                (sdcard_state == DevStorage::SdcardState::HAS_SDCARD_NORMAL ||
                 sdcard_state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL));

    // External/removable destinations track removable media independently of the primary medium.
    if (removable == "read_only" || removable == "absent" || removable == "unknown")
        return false;
    bool removable_present  = false;
    bool removable_abnormal = false;
    if (removable == "ready") {
        removable_present = true;
    } else if (removable == "error") {
        removable_present  = true;
        removable_abnormal = true;
    } else {
        // No removable_state reported: fall back to the canonical root state only when it is not internal.
        if (medium == "internal")
            return false;
        removable_present  = sdcard_state == DevStorage::SdcardState::HAS_SDCARD_NORMAL ||
                             sdcard_state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL;
        removable_abnormal = sdcard_state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL;
    }
    if (!removable_present)
        return false;
    // Read-only or absent canonical media cannot accept an upload.
    if (sdcard_state == DevStorage::SdcardState::NO_SDCARD ||
        sdcard_state == DevStorage::SdcardState::HAS_SDCARD_READONLY)
        return false;
    // Match SendJob's abnormal-storage opt-in for error/abnormal removable media.
    if ((removable_abnormal || sdcard_state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL) &&
        !allow_abnormal_storage)
        return false;
    return true;
}

bool upload_storage_selected_available(const MachineObject* obj, const std::vector<UploadDestination>& destinations,
                                       const std::string& storage, bool allow_abnormal_storage)
{
    if (!obj || storage.empty())
        return false;
    for (const UploadDestination& offered : destinations) {
        if (offered.storage.id == storage)
            return upload_storage_available(obj, offered.storage, allow_abnormal_storage);
    }
    return false;
}

SendUploadPlan send_upload_plan(UploadDiscoveryState discovery, PrinterUploadFailureAction failure_action,
                                bool usable_storage)
{
    switch (discovery) {
    case UploadDiscoveryState::Idle:
    case UploadDiscoveryState::Pending:
        return SendUploadPlan::Blocked;
    case UploadDiscoveryState::Ready:
        return SendUploadPlan::Upload;
    case UploadDiscoveryState::Unsupported:
        return SendUploadPlan::SendJob;
    case UploadDiscoveryState::Failed:
        return failure_action == PrinterUploadFailureAction::UseSendJob && usable_storage
                   ? SendUploadPlan::SendJob
                   : SendUploadPlan::Blocked;
    }
    return SendUploadPlan::Blocked;
}

PrintDialogStatus upload_discovery_failure_status(PrinterUploadFailureAction failure_action, bool usable_storage)
{
    if (failure_action == PrinterUploadFailureAction::Stop)
        return PrintDialogStatus::PrintStatusPublicInitFailed;
    return usable_storage ? PrintDialogStatus::PrintStatusReadingFinished : PrintDialogStatus::PrintStatusNoSdcard;
}

bool upload_send_job_storage_available(const MachineObject* obj, bool allow_abnormal_storage)
{
    if (!obj || !obj->GetStorage())
        return false;
    const DevStorage::SdcardState state = obj->GetStorage()->get_sdcard_state();
    if (state == DevStorage::SdcardState::HAS_SDCARD_NORMAL)
        return true;
    return allow_abnormal_storage && state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL;
}

std::vector<UploadDestination> upload_destinations(const MachineObject* obj,
                                                   const std::vector<PrinterUploadStorage>& storages,
                                                   bool allow_abnormal_storage)
{
    std::vector<UploadDestination> destinations;
    destinations.reserve(storages.size());
    for (const PrinterUploadStorage& storage : storages) {
        UploadDestination destination;
        destination.storage   = storage;
        destination.internal  = upload_destination_is_internal(obj, storage);
        destination.available = upload_storage_available(obj, storage, allow_abnormal_storage);
        destinations.push_back(std::move(destination));
    }
    return destinations;
}

bool refresh_upload_destinations(const MachineObject* obj, std::vector<UploadDestination>& destinations,
                                 bool allow_abnormal_storage)
{
    bool changed = false;
    for (UploadDestination& destination : destinations) {
        const bool internal  = upload_destination_is_internal(obj, destination.storage);
        const bool available = upload_storage_available(obj, destination.storage, allow_abnormal_storage);
        if (internal != destination.internal || available != destination.available) {
            destination.internal  = internal;
            destination.available = available;
            changed               = true;
        }
    }
    return changed;
}

std::string upload_selection_for_destinations(const std::vector<UploadDestination>& destinations,
                                              const std::string& previous_selection)
{
    if (!previous_selection.empty()) {
        for (const UploadDestination& destination : destinations) {
            if (destination.storage.id == previous_selection && destination.available)
                return destination.storage.id;
        }
    }
    for (const UploadDestination& destination : destinations) {
        if (destination.available)
            return destination.storage.id;
    }
    return {};
}

bool upload_binding_is_current(std::uint64_t frozen_epoch, const std::string& frozen_dev_id,
                               const std::weak_ptr<IPrinterAgent>& frozen_agent, std::uint64_t frozen_generation,
                               std::uint64_t current_epoch, const std::string& current_dev_id,
                               const std::weak_ptr<IPrinterAgent>& current_agent, std::uint64_t current_generation)
{
    return frozen_epoch == current_epoch && frozen_dev_id == current_dev_id &&
           frozen_agent.lock() == current_agent.lock() && frozen_generation == current_generation;
}

void SendToPrinterDialog::apply_upload_storage_discovery(const PrinterUploadStorageList& result, const std::string& dev_id,
                                                         const std::weak_ptr<IPrinterAgent>& weak_agent,
                                                         std::uint64_t generation, std::uint64_t epoch)
{
    if (epoch != m_upload_epoch || dev_id != m_upload_dev_id || weak_agent.lock() != m_upload_agent.lock() ||
        generation != m_upload_generation || !upload_target_is_current(dev_id, weak_agent, generation))
        return;
    if (m_upload_discovery != UploadDiscoveryState::Pending)
        return;

    DeviceManager* dev = wxGetApp().getDeviceManager();
    MachineObject* obj = dev ? dev->get_my_machine(dev_id) : nullptr;
    if (result.error != 0) {
        cancel_upload_session();
        m_upload_discovery = UploadDiscoveryState::Failed;
        m_upload_failure_action = result.failure_action;
        m_upload_agent = weak_agent;
        m_upload_dev_id = dev_id;
        m_upload_generation = generation;
        m_upload_discovery_message = result.message.empty()
            ? std::string(_u8L("Failed to initialize the printer file transfer. Please check the connection and try again."))
            : result.message;
        const bool usable_storage = upload_send_job_storage_available(obj, upload_abnormal_storage_allowed());
        const PrintDialogStatus status = upload_discovery_failure_status(result.failure_action, usable_storage);
        show_status(status);
        if (!m_upload_discovery_message.empty() && status != PrintDialogStatus::PrintStatusNoSdcard)
            update_print_status_msg(from_u8(m_upload_discovery_message), true, true);
        return;
    }

    m_upload_discovery = UploadDiscoveryState::Ready;
    m_upload_failure_action = PrinterUploadFailureAction::Stop;
    m_upload_discovery_message.clear();
    update_storage_list(upload_destinations(obj, result.storages, upload_abnormal_storage_allowed()));
    const bool any_available = std::any_of(m_upload_destinations.begin(), m_upload_destinations.end(),
                                           [](const UploadDestination& destination) { return destination.available; });
    if (!any_available) {
        show_status(PrintDialogStatus::PrintStatusNoSdcard);
        return;
    }
    show_status(PrintDialogStatus::PrintStatusReadingFinished);
    update_print_status_msg(wxEmptyString, false, true);
}

bool SendToPrinterDialog::selected_upload_storage_available(const MachineObject* obj, const std::string& storage, bool refresh_ui)
{
    const bool available = upload_storage_selected_available(obj, m_upload_destinations, storage,
                                                              upload_abnormal_storage_allowed());
    if (refresh_ui)
        refresh_storage_list(obj);
    return available;
}

void SendToPrinterDialog::refresh_storage_list(const MachineObject* obj)
{
    if (refresh_upload_destinations(obj, m_upload_destinations, upload_abnormal_storage_allowed()))
        rebuild_storage_controls();
}

void SendToPrinterDialog::abort_sending_to_prepare(const wxString& message)
{
    m_is_canceled = true;
    m_export_3mf_cancel = false;
    m_worker->cancel_all();
    cancel_upload_session();
    show_status(PrintDialogStatus::PrintStatusPublicUploadFiled);
    update_print_status_msg(message, true, true);
}

void SendToPrinterDialog::recover_from_sending_target_change()
{
    if (!m_is_in_sending_mode)
        return;
    BOOST_LOG_TRIVIAL(info) << "send_job: printer target changed during sending, returning to prepare mode";
    abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
}

void SendToPrinterDialog::stripWhiteSpace(std::string& str)
{
    if (str == "") { return; }

    std::string::iterator cur_it;
    cur_it = str.begin();

    while (cur_it != str.end()) {
        if ((*cur_it) == '\n' || (*cur_it) == ' ') {
            cur_it = str.erase(cur_it);
        }
        else {
            cur_it++;
        }
    }
}

wxString SendToPrinterDialog::format_text(wxString &m_msg)
{

	if (wxGetApp().app_config->get("language") != "zh_CN") { return m_msg; }

	wxString out_txt = m_msg;
	wxString count_txt = "";
	int      new_line_pos = 0;

	for (int i = 0; i < m_msg.length(); i++) {
		auto text_size = m_statictext_printer_msg->GetTextExtent(count_txt);
		if (text_size.x < (FromDIP(400))) {
			count_txt += m_msg[i];
		}
		else {
			out_txt.insert(i - 1, '\n');
			count_txt = "";
		}
	}
	return out_txt;
}

void SendToPrinterDialog::check_focus(wxWindow* window)
{
    if (window == m_rename_input || window == m_rename_input->GetTextCtrl()) {
        on_rename_enter();
    }
}

void SendToPrinterDialog::check_fcous_state(wxWindow* window)
{
    check_focus(window);
    auto children = window->GetChildren();
    for (auto child : children) {
        check_fcous_state(child);
    }
}

void SendToPrinterDialog::on_rename_click(wxCommandEvent& event)
{
    auto* agent = wxGetApp().getAgent();
    const auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    const bool supports_directories = printer_agent && printer_agent->supports_upload_directories();
    m_rename_input->GetTextCtrl()->SetToolTip(supports_directories ? _L("Use forward slashes ( / ) as a directory separator if needed.") : wxString{});
    m_is_rename_mode = true;
    m_rename_input->GetTextCtrl()->SetValue(m_current_project_name);
    m_rename_switch_panel->SetSelection(1);
    m_rename_input->GetTextCtrl()->SetFocus();
    m_rename_input->GetTextCtrl()->SetInsertionPointEnd();
}

void SendToPrinterDialog::on_rename_enter()
{
    if (m_is_rename_mode == false) {
        return;
    }
    else {
        m_is_rename_mode = false;
    }

    auto     new_file_name = m_rename_input->GetTextCtrl()->GetValue();

    wxString temp;
    int      num = 0;
    for (auto t : new_file_name) {
        if (t == wxString::FromUTF8("\x20")) {
            num++;
            if (num == 1) temp += t;
        } else {
            num = 0;
            temp += t;
        }
    }
    if (new_file_name.find('/') == wxString::npos)
        new_file_name = temp;

    auto     m_valid_type = Valid;
    wxString info_line;

    auto* agent = wxGetApp().getAgent();
    const auto printer_agent = agent ? agent->get_printer_agent() : nullptr;
    const bool supports_directories = printer_agent && printer_agent->supports_upload_directories();
    const char* unusable_symbols = supports_directories ? "<>[]:\\|?*\"" : "<>[]:/\\|?*\"";

    const std::string unusable_suffix = PresetCollection::get_suffix_modified(); //"(modified)";
    for (size_t i = 0; i < std::strlen(unusable_symbols); i++) {
        if (new_file_name.find_first_of(unusable_symbols[i]) != std::string::npos) {
            info_line = _L("Name is invalid;") + "\n" + _L("illegal characters:") + " " + unusable_symbols;
            m_valid_type = NoValid;
            break;
        }
    }

    std::string name = new_file_name.utf8_string();
    std::string directory;
    if (m_valid_type == Valid && !split_upload_path(name, directory, supports_directories)) {
        info_line = _L("Invalid upload path. Use a relative directory and a file name.");
        m_valid_type = NoValid;
    }

    if (m_valid_type == Valid && new_file_name.find(unusable_suffix) != std::string::npos) {
        info_line = _L("Name is invalid;") + "\n" + _L("illegal suffix:") + "\n\t" + from_u8(PresetCollection::get_suffix_modified());
        m_valid_type = NoValid;
    }

    if (m_valid_type == Valid && new_file_name.empty()) {
        info_line = _L("The name field is not allowed to be empty.");
        m_valid_type = NoValid;
    }

    if (m_valid_type == Valid && new_file_name.find_first_of(' ') == 0) {
        info_line = _L("The name is not allowed to start with a space.");
        m_valid_type = NoValid;
    }

    if (m_valid_type == Valid && new_file_name.find_last_of(' ') == new_file_name.length() - 1) {
        info_line = _L("The name is not allowed to end with a space.");
        m_valid_type = NoValid;
    }

    if (m_valid_type == Valid && new_file_name.size() >= 100) {
        info_line    = _L("The name length exceeds the limit.");
        m_valid_type = NoValid;
    }

    if (m_valid_type != Valid) {
        MessageDialog msg_wingow(nullptr, info_line, "", wxICON_WARNING | wxOK);
        if (msg_wingow.ShowModal() == wxID_OK) {
            m_rename_switch_panel->SetSelection(0);
            m_rename_text->SetLabel(m_current_project_name);
            m_rename_normal_panel->Layout();
            return;
        }
    }

    m_current_project_name = new_file_name;
    m_rename_switch_panel->SetSelection(0);
    m_rename_text->SetLabel(m_current_project_name);
    m_rename_normal_panel->Layout();
}

SendToPrinterDialog::SendToPrinterDialog(Plater *plater)
    : DPIDialog(static_cast<wxWindow *>(wxGetApp().mainframe), wxID_ANY, _L("Send to Printer storage"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    , m_plater(plater), m_export_3mf_cancel(false)
{
#ifdef __WINDOWS__
    SetDoubleBuffered(true);
#endif //__WINDOWS__

    // bind
    Bind(wxEVT_CLOSE_WINDOW, &SendToPrinterDialog::on_cancel, this);

    // font
    SetFont(wxGetApp().normal_font());

    Freeze();
    SetBackgroundColour(m_colour_def_color);

    m_sizer_main = new wxBoxSizer(wxVERTICAL);

    m_sizer_main->SetMinSize(wxSize(0, -1));
    m_line_top = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    m_line_top->SetBackgroundColour(wxColour(166, 169, 170));

    m_scrollable_region       = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_sizer_scrollable_region = new wxBoxSizer(wxVERTICAL);

    m_panel_image = new wxPanel(m_scrollable_region, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_panel_image->SetBackgroundColour(m_colour_def_color);

    sizer_thumbnail = new wxBoxSizer(wxVERTICAL);
    m_thumbnailPanel = new ThumbnailPanel(m_panel_image);
    m_thumbnailPanel->SetSize(wxSize(FromDIP(256), FromDIP(256)));
    m_thumbnailPanel->SetMinSize(wxSize(FromDIP(256), FromDIP(256)));
    m_thumbnailPanel->SetMaxSize(wxSize(FromDIP(256), FromDIP(256)));
    sizer_thumbnail->Add(m_thumbnailPanel, 0, wxEXPAND, 0);
    m_panel_image->SetSizer(sizer_thumbnail);
    m_panel_image->Layout();

    auto m_model_title = new StaticLine(m_scrollable_region, false, _L("Model Information"));
    m_model_title->SetFont(::Label::Head_14);
    m_model_title->SetForegroundColour(0x363636);
    m_model_title->SetBackgroundColour(m_colour_def_color);

    wxBoxSizer *m_sizer_basic        = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *m_sizer_basic_weight = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *m_sizer_basic_time   = new wxBoxSizer(wxHORIZONTAL);

    auto timeimg = new wxStaticBitmap(m_scrollable_region, wxID_ANY, create_scaled_bitmap("print-time", this, 18), wxDefaultPosition, wxSize(FromDIP(18), FromDIP(18)), 0);
    m_img_time = timeimg; // ORCA
    m_sizer_basic_weight->Add(timeimg, 1, wxEXPAND | wxALL, FromDIP(5));
    m_stext_time = new wxStaticText(m_scrollable_region, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxALIGN_RIGHT);
    m_sizer_basic_weight->Add(m_stext_time, 0, wxALL, FromDIP(5));
    m_sizer_basic->Add(m_sizer_basic_weight, 0, wxALIGN_CENTER, 0);
    m_sizer_basic->Add(0, 0, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));

    auto weightimg = new wxStaticBitmap(m_scrollable_region, wxID_ANY, create_scaled_bitmap("print-weight", this, 18), wxDefaultPosition, wxSize(FromDIP(18), FromDIP(18)), 0);
    m_img_weight = weightimg; // ORCA
    m_sizer_basic_time->Add(weightimg, 1, wxEXPAND | wxALL, FromDIP(5));
    m_stext_weight = new wxStaticText(m_scrollable_region, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxALIGN_LEFT);
    m_sizer_basic_time->Add(m_stext_weight, 0, wxALL, FromDIP(5));
    m_sizer_basic->Add(m_sizer_basic_time, 0, wxALIGN_CENTER, 0);

    wxBoxSizer *m_sizer_printer = new wxBoxSizer(wxHORIZONTAL);

    auto m_printer_title = new StaticLine(this, false, _L("Printer"));
    m_printer_title->SetFont(::Label::Head_14);
    m_printer_title->SetForegroundColour(0x363636);

    m_comboBox_printer = new ::ComboBox(this, wxID_ANY, "", wxDefaultPosition, wxSize(FromDIP(250), -1), 0, nullptr, wxCB_READONLY);
    m_comboBox_printer->Bind(wxEVT_COMBOBOX, &SendToPrinterDialog::on_selection_changed, this);

    m_sizer_printer->Add(m_comboBox_printer, 1, wxEXPAND | wxRIGHT, FromDIP(5));

    m_button_refresh = new Button(this, _L("Refresh"));
    m_button_refresh->SetStyle(ButtonStyle::Confirm, ButtonType::Window);
    m_button_refresh->Bind(wxEVT_BUTTON, &SendToPrinterDialog::on_refresh, this);

    m_sizer_printer->Add(m_button_refresh, 0, wxALL | wxLEFT, FromDIP(5));

    /*select storage*/
    m_storage_panel = new wxPanel(this);
    m_storage_panel->SetBackgroundColour(*wxWHITE);
    m_storage_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_storage_panel->SetSizer(m_storage_sizer);
    m_storage_panel->Layout();

    // try to connect
    m_statictext_printer_msg = new wxStaticText(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(400), -1), wxALIGN_CENTER_HORIZONTAL);
    m_statictext_printer_msg->SetFont(::Label::Body_13);
    m_statictext_printer_msg->SetForegroundColour(*wxBLACK);
    m_statictext_printer_msg->Hide();

    wxBoxSizer *m_sizer_connecting      = new wxBoxSizer(wxHORIZONTAL);
    m_connecting_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize);

    m_connecting_printer_msg = new wxStaticText(m_connecting_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER_HORIZONTAL);
    m_connecting_printer_msg->SetFont(::Label::Body_13);
    m_connecting_printer_msg->SetForegroundColour(*wxBLACK);
    m_connecting_printer_msg->SetLabel(_L("Try to connect"));
    /*m_connecting_printer_msg->Hide();*/
    m_connecting_printer_msg->Show();

    std::vector<std::string> list{"ams_rfid_1", "ams_rfid_2", "ams_rfid_3", "ams_rfid_4"};
    m_animaicon = new AnimaIcon(m_connecting_panel, wxID_ANY, list, "refresh_printer", 100);
    m_sizer_connecting->Add(m_connecting_printer_msg, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
    m_sizer_connecting->Add(m_animaicon, 0, wxALIGN_CENTER_VERTICAL);

    m_connecting_panel->SetSizer(m_sizer_connecting);
    m_connecting_panel->Layout();
    m_connecting_panel->Fit();
    m_connecting_panel->Hide();

    m_simplebook   = new wxSimplebook(this, wxID_ANY, wxDefaultPosition, SELECT_MACHINE_DIALOG_SIMBOOK_SIZE, 0);

    // perpare mode
    m_panel_prepare = new wxPanel(m_simplebook, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_panel_prepare->SetBackgroundColour(m_colour_def_color);
    // m_panel_prepare->SetBackgroundColour(wxColour(135,206,250));
    wxBoxSizer *m_sizer_prepare = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer *m_sizer_pcont   = new wxBoxSizer(wxHORIZONTAL);

    m_sizer_prepare->Add(0, 0, 1, wxTOP, FromDIP(15));
    m_sizer_pcont->Add(0, 0, 1, wxEXPAND, 0);
    m_button_ensure = new Button(m_panel_prepare, _L("Send"));
    m_button_ensure->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);

    m_button_ensure->Bind(wxEVT_BUTTON, &SendToPrinterDialog::on_ok, this);
    m_sizer_pcont->Add(m_button_ensure, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
    m_sizer_prepare->Add(m_sizer_pcont, 0, wxEXPAND, 0);
    m_panel_prepare->SetSizer(m_sizer_prepare);
    m_panel_prepare->Layout();
    m_simplebook->AddPage(m_panel_prepare, wxEmptyString, true);

    // sending mode
    m_status_bar    = std::make_shared<BBLStatusBarSend>(m_simplebook);
    m_panel_sending = m_status_bar->get_panel();
    m_simplebook->AddPage(m_panel_sending, wxEmptyString, false);
    
    m_worker = std::make_unique<PlaterWorker<BoostThreadWorker>>(this, m_status_bar, "send_worker");

    // finish mode
    m_panel_finish = new wxPanel(m_simplebook, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_panel_finish->SetBackgroundColour(wxColour(135, 206, 250));
    wxBoxSizer *m_sizer_finish   = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *m_sizer_finish_v = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer *m_sizer_finish_h = new wxBoxSizer(wxHORIZONTAL);

    auto imgsize      = FromDIP(25);
    auto completedimg = new wxStaticBitmap(m_panel_finish, wxID_ANY, create_scaled_bitmap("completed", m_panel_finish, 25), wxDefaultPosition, wxSize(imgsize, imgsize), 0);
    m_img_completed = completedimg; // ORCA
    m_sizer_finish_h->Add(completedimg, 0, wxALIGN_CENTER | wxALL, FromDIP(5));

    m_statictext_finish = new wxStaticText(m_panel_finish, wxID_ANY, _L("Send complete"), wxDefaultPosition, wxDefaultSize, 0);
    m_statictext_finish->Wrap(-1);
    m_statictext_finish->SetForegroundColour(wxColour(0, 150, 136));
    m_sizer_finish_h->Add(m_statictext_finish, 0, wxALIGN_CENTER | wxALL, FromDIP(5));

    m_sizer_finish_v->Add(m_sizer_finish_h, 1, wxALIGN_CENTER, 0);

    m_sizer_finish->Add(m_sizer_finish_v, 1, wxALIGN_CENTER, 0);

    m_panel_finish->SetSizer(m_sizer_finish);
    m_panel_finish->Layout();
    m_sizer_finish->Fit(m_panel_finish);
    m_simplebook->AddPage(m_panel_finish, wxEmptyString, false);

    //show bind failed info
    m_sw_print_failed_info = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(380), FromDIP(125)), wxVSCROLL);
    m_sw_print_failed_info->SetBackgroundColour(*wxWHITE);
    m_sw_print_failed_info->SetScrollRate(0, FromDIP(20));
    m_sw_print_failed_info->SetMinSize(wxSize(FromDIP(380), FromDIP(125)));
    m_sw_print_failed_info->SetMaxSize(wxSize(FromDIP(380), FromDIP(125)));

    wxBoxSizer* sizer_print_failed_info = new wxBoxSizer(wxVERTICAL);
    m_sw_print_failed_info->SetSizer(sizer_print_failed_info);

    wxBoxSizer* sizer_error_code = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* sizer_error_desc = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer* sizer_extra_info = new wxBoxSizer(wxHORIZONTAL);

    auto st_title_error_code = new wxStaticText(m_sw_print_failed_info, wxID_ANY, _L("Error code"));
    auto st_title_error_code_doc = new wxStaticText(m_sw_print_failed_info, wxID_ANY, ": ");
    m_st_txt_error_code = new Label(m_sw_print_failed_info, wxEmptyString);
    st_title_error_code->SetForegroundColour(0x909090);
    st_title_error_code_doc->SetForegroundColour(0x909090);
    m_st_txt_error_code->SetForegroundColour(0x909090);
    st_title_error_code->SetFont(::Label::Body_13);
    st_title_error_code_doc->SetFont(::Label::Body_13);
    m_st_txt_error_code->SetFont(::Label::Body_13);
    st_title_error_code->SetMinSize(wxSize(FromDIP(74), -1));
    st_title_error_code->SetMaxSize(wxSize(FromDIP(74), -1));
    m_st_txt_error_code->SetMinSize(wxSize(FromDIP(260), -1));
    m_st_txt_error_code->SetMaxSize(wxSize(FromDIP(260), -1));
    sizer_error_code->Add(st_title_error_code, 0, wxALL, 0);
    sizer_error_code->Add(st_title_error_code_doc, 0, wxALL, 0);
    sizer_error_code->Add(m_st_txt_error_code, 0, wxALL, 0);

    auto st_title_error_desc = new wxStaticText(m_sw_print_failed_info, wxID_ANY, _L("Error desc"));
    auto st_title_error_desc_doc = new wxStaticText(m_sw_print_failed_info, wxID_ANY, ": ");
    m_st_txt_error_desc = new Label(m_sw_print_failed_info, wxEmptyString);
    st_title_error_desc->SetForegroundColour(0x909090);
    st_title_error_desc_doc->SetForegroundColour(0x909090);
    m_st_txt_error_desc->SetForegroundColour(0x909090);
    st_title_error_desc->SetFont(::Label::Body_13);
    st_title_error_desc_doc->SetFont(::Label::Body_13);
    m_st_txt_error_desc->SetFont(::Label::Body_13);
    st_title_error_desc->SetMinSize(wxSize(FromDIP(74), -1));
    st_title_error_desc->SetMaxSize(wxSize(FromDIP(74), -1));
    m_st_txt_error_desc->SetMinSize(wxSize(FromDIP(260), -1));
    m_st_txt_error_desc->SetMaxSize(wxSize(FromDIP(260), -1));
    sizer_error_desc->Add(st_title_error_desc, 0, wxALL, 0);
    sizer_error_desc->Add(st_title_error_desc_doc, 0, wxALL, 0);
    sizer_error_desc->Add(m_st_txt_error_desc, 0, wxALL, 0);

    auto st_title_extra_info = new wxStaticText(m_sw_print_failed_info, wxID_ANY, _L("Extra info"));
    auto st_title_extra_info_doc = new wxStaticText(m_sw_print_failed_info, wxID_ANY, ": ");
    m_st_txt_extra_info = new Label(m_sw_print_failed_info, wxEmptyString);
    st_title_extra_info->SetForegroundColour(0x909090);
    st_title_extra_info_doc->SetForegroundColour(0x909090);
    m_st_txt_extra_info->SetForegroundColour(0x909090);
    st_title_extra_info->SetFont(::Label::Body_13);
    st_title_extra_info_doc->SetFont(::Label::Body_13);
    m_st_txt_extra_info->SetFont(::Label::Body_13);
    st_title_extra_info->SetMinSize(wxSize(FromDIP(74), -1));
    st_title_extra_info->SetMaxSize(wxSize(FromDIP(74), -1));
    m_st_txt_extra_info->SetMinSize(wxSize(FromDIP(260), -1));
    m_st_txt_extra_info->SetMaxSize(wxSize(FromDIP(260), -1));
    sizer_extra_info->Add(st_title_extra_info, 0, wxALL, 0);
    sizer_extra_info->Add(st_title_extra_info_doc, 0, wxALL, 0);
    sizer_extra_info->Add(m_st_txt_extra_info, 0, wxALL, 0);

    // ORCA standardized HyperLink
    m_link_network_state = new HyperLink(m_sw_print_failed_info, _L("Check the status of current system services"), wxGetApp().link_to_network_check());
    m_link_network_state->SetFont(::Label::Body_12);

    sizer_print_failed_info->Add(m_link_network_state, 0, wxLEFT, 5);
    sizer_print_failed_info->Add(sizer_error_code, 0, wxLEFT, 5);
    sizer_print_failed_info->Add(0, 0, 0, wxTOP, FromDIP(3));
    sizer_print_failed_info->Add(sizer_error_desc, 0, wxLEFT, 5);
    sizer_print_failed_info->Add(0, 0, 0, wxTOP, FromDIP(3));
    sizer_print_failed_info->Add(sizer_extra_info, 0, wxLEFT, 5);

    // bind
    Bind(EVT_SHOW_ERROR_INFO_SEND, [this](auto& e) {
        show_print_failed_info(true);
    });

    // bind
    Bind(EVT_UPDATE_USER_MACHINE_LIST, &SendToPrinterDialog::update_printer_combobox, this);
    Bind(EVT_PRINT_JOB_CANCEL, &SendToPrinterDialog::on_print_job_cancel, this);


    m_sizer_scrollable_region->Add(m_panel_image, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    m_sizer_scrollable_region->Add(0, 0, 0, wxTOP, FromDIP(10));
    m_sizer_scrollable_region->Add(m_model_title, 0, wxEXPAND);
    m_sizer_scrollable_region->AddSpacer(FromDIP(5));
    m_sizer_scrollable_region->Add(m_sizer_basic, 0, wxALIGN_CENTER_HORIZONTAL, 0);
	m_scrollable_region->SetSizer(m_sizer_scrollable_region);
	m_scrollable_region->Layout();

    //file name
    //rename normal
    m_rename_switch_panel = new wxSimplebook(this);
    m_rename_switch_panel->SetSize(wxSize(FromDIP(420), FromDIP(25)));
    m_rename_switch_panel->SetMinSize(wxSize(FromDIP(420), FromDIP(25)));
    m_rename_switch_panel->SetMaxSize(wxSize(FromDIP(420), FromDIP(25)));

    m_rename_normal_panel = new wxPanel(m_rename_switch_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_rename_normal_panel->SetBackgroundColour(*wxWHITE);
    rename_sizer_v = new wxBoxSizer(wxVERTICAL);
    rename_sizer_h = new wxBoxSizer(wxHORIZONTAL);

    m_rename_text = new wxStaticText(m_rename_normal_panel, wxID_ANY, wxT("MyLabel"), wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    m_rename_text->SetForegroundColour(*wxBLACK);
    m_rename_text->SetFont(::Label::Body_13);
    m_rename_text->SetMaxSize(wxSize(FromDIP(390), -1));
    m_rename_button = new Button(m_rename_normal_panel, "", "rename_edit", wxBORDER_NONE, 13); // ORCA Match edit icon and its size
    m_rename_button->SetBackgroundColor(*wxWHITE);
    m_rename_button->SetBackgroundColour(*wxWHITE);

    rename_sizer_h->Add(m_rename_text, 0, wxALIGN_CENTER, 0);
    rename_sizer_h->Add(m_rename_button, 0, wxALIGN_CENTER, 0);
    rename_sizer_v->Add(rename_sizer_h, 1, wxALIGN_CENTER, 0);
    m_rename_normal_panel->SetSizer(rename_sizer_v);
    m_rename_normal_panel->Layout();
    rename_sizer_v->Fit(m_rename_normal_panel);

    //rename edit
    auto m_rename_edit_panel = new wxPanel(m_rename_switch_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL);
    m_rename_edit_panel->SetBackgroundColour(*wxWHITE);
    auto rename_edit_sizer_v = new wxBoxSizer(wxVERTICAL);

    m_rename_input = new ::TextInput(m_rename_edit_panel, wxEmptyString, wxEmptyString, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    m_rename_input->GetTextCtrl()->SetFont(::Label::Body_13);
    m_rename_input->SetSize(wxSize(FromDIP(380), FromDIP(24)));
    m_rename_input->SetMinSize(wxSize(FromDIP(380), FromDIP(24)));
    m_rename_input->SetMaxSize(wxSize(FromDIP(380), FromDIP(24)));
    m_rename_input->Bind(wxEVT_TEXT_ENTER, [this](auto& e) {on_rename_enter();});
    m_rename_input->Bind(wxEVT_KILL_FOCUS, [this](auto& e) {
        if (!m_rename_input->HasFocus() && !m_rename_text->HasFocus())
            on_rename_enter();
        else
            e.Skip(); });
    rename_edit_sizer_v->Add(m_rename_input, 1, wxALIGN_CENTER, 0);


    m_rename_edit_panel->SetSizer(rename_edit_sizer_v);
    m_rename_edit_panel->Layout();
    rename_edit_sizer_v->Fit(m_rename_edit_panel);

    m_rename_button->Bind(wxEVT_BUTTON, &SendToPrinterDialog::on_rename_click, this);
    m_rename_switch_panel->AddPage(m_rename_normal_panel, wxEmptyString, true);
    m_rename_switch_panel->AddPage(m_rename_edit_panel, wxEmptyString, false);

    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_ESCAPE) {
            if (m_rename_switch_panel->GetSelection() == 0) {
                e.Skip();
            }
            else {
                m_rename_switch_panel->SetSelection(0);
                m_rename_text->SetLabel(m_current_project_name);
                m_rename_normal_panel->Layout();
            }
        }
        else {
            e.Skip();
        }
        });

    m_panel_prepare->Bind(wxEVT_LEFT_DOWN, [this](auto& e) {
        check_fcous_state(this);
        e.Skip();
        });

    m_scrollable_region->Bind(wxEVT_LEFT_DOWN, [this](auto& e) {
        check_fcous_state(this);
        e.Skip();
        });

    Bind(wxEVT_LEFT_DOWN, [this](auto& e) {
        check_fcous_state(this);
        e.Skip();
        });

    m_sizer_main->Add(m_line_top, 0, wxEXPAND, 0);
    m_sizer_main->Add(0, 0, 0, wxTOP, FromDIP(10));
    m_sizer_main->Add(m_scrollable_region, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));
    m_sizer_main->Add(0, 0, 0, wxEXPAND | wxTOP, FromDIP(6));
    m_sizer_main->Add(m_rename_switch_panel, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    m_sizer_main->Add(0, 0, 0, wxEXPAND | wxTOP, FromDIP(12));
    m_sizer_main->Add(m_printer_title, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));
    m_sizer_main->AddSpacer(FromDIP(10));
    m_sizer_main->Add(m_sizer_printer, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));
    m_sizer_main->Add(m_storage_panel, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP , FromDIP(8));
    m_sizer_main->Add(0, 0, 0, wxEXPAND | wxTOP, FromDIP(11));
    m_sizer_main->Add(m_statictext_printer_msg, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    m_sizer_main->Add(m_connecting_panel, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    m_sizer_main->Add(0, 1, 0, wxTOP, FromDIP(15));
    m_sizer_main->Add(m_simplebook, 0, wxALIGN_CENTER_HORIZONTAL, 0);
    m_sizer_main->Add(m_sw_print_failed_info, 0, wxALIGN_CENTER, 0);
    m_sizer_main->Add(0, 0, 0, wxEXPAND | wxTOP, FromDIP(13));

     m_last_refresh_time = wxDateTime::Now();
    show_print_failed_info(false);
    SetSizer(m_sizer_main);
    Layout();
    Fit();
    Thaw();

    init_bind();
    init_timer();
    // CenterOnParent();
    Centre(wxBOTH);
    wxGetApp().UpdateDlgDarkUI(this);
}

void SendToPrinterDialog::update_storage_list(const std::vector<UploadDestination>& destinations)
{
    m_upload_destinations = destinations;
    rebuild_storage_controls();
}

void SendToPrinterDialog::rebuild_storage_controls()
{
    const std::string previous = m_selected_storage;
    m_selected_storage = upload_selection_for_destinations(m_upload_destinations, previous);
    m_storage_sizer->Clear();
    m_storage_radioBox.clear();
    m_storage_panel->DestroyChildren();

    for (const UploadDestination& destination : m_upload_destinations) {
        const bool available = destination.available;
        RadioBox* radiobox = new RadioBox(m_storage_panel);
        Label    *storage_text = new Label(m_storage_panel);

        if (destination.internal)
            storage_text->SetLabel(_L("Internal Storage"));
        else
            storage_text->SetLabel(_L("External Storage"));
        storage_text->SetForegroundColour(StateColor::darkModeColorFor(available ? wxColour("#000000") : wxColour("#CECECE")));
        if (available)
            radiobox->Enable();
        else
            radiobox->Disable();
        radiobox->Bind(wxEVT_LEFT_DOWN, [this, radiobox, selectd_storage = destination.storage.id](auto& e) {
            for (const auto& radio : m_storage_radioBox) {
                radio->SetValue(false);
            }
            radiobox->SetValue(true);
            m_selected_storage = selectd_storage;
        });

        m_storage_sizer->Add(radiobox, 0, wxALIGN_CENTER, 0);
        m_storage_sizer->Add(0, 0, 0, wxEXPAND|wxLEFT, FromDIP(6));
        m_storage_sizer->Add(storage_text, 0, wxALIGN_CENTER,0);
        m_storage_sizer->AddSpacer(20);
        m_storage_radioBox.push_back(radiobox);
    }

    if (!m_storage_radioBox.empty()) {
        m_storage_sizer->Add(0, 0, 0, wxEXPAND, FromDIP(6));
        if (!m_selected_storage.empty()) {
            for (std::size_t i = 0; i < m_upload_destinations.size() && i < m_storage_radioBox.size(); ++i) {
                if (m_upload_destinations[i].storage.id == m_selected_storage) {
                    m_storage_radioBox[i]->SetValue(true);
                    break;
                }
            }
        }
    }

    m_storage_panel->Layout();
    m_storage_panel->Fit();
    Layout();
    Fit();
}
void SendToPrinterDialog::update_print_error_info(int code, std::string msg, std::string extra)
{
    m_print_error_code = code;
    m_print_error_msg = msg;
    m_print_error_extra = extra;
}

void SendToPrinterDialog::show_print_failed_info(bool show, int code, wxString description, wxString extra)
{
    if (show) {
        if (!m_sw_print_failed_info->IsShown()) {
            m_sw_print_failed_info->Show(true);

            m_st_txt_error_code->SetLabelText(wxString::Format("%d", m_print_error_code));
            m_st_txt_error_desc->SetLabelText( wxGetApp().filter_string(m_print_error_msg));
            m_st_txt_extra_info->SetLabelText( wxGetApp().filter_string(m_print_error_extra));

            m_st_txt_error_code->Wrap(FromDIP(260));
            m_st_txt_error_desc->Wrap(FromDIP(260));
            m_st_txt_extra_info->Wrap(FromDIP(260));

            // Lays out the fixed-size panel, which gets no size event on macOS
            m_sw_print_failed_info->FitInside();
        }
        else {
            m_sw_print_failed_info->Show(false);
        }
        Layout();
        Fit();
    }
    else {
        if (!m_sw_print_failed_info->IsShown()) { return; }
        m_sw_print_failed_info->Show(false);
        m_st_txt_error_code->SetLabelText(wxEmptyString);
        m_st_txt_error_desc->SetLabelText(wxEmptyString);
        m_st_txt_extra_info->SetLabelText(wxEmptyString);
        Layout();
        Fit();
    }
}

void SendToPrinterDialog::prepare_mode()
{
    m_is_in_sending_mode = false;
    m_sending_dev_id.clear();
    m_sending_generation = 0;
    m_sending_agent.reset();
    m_sending_storage.clear();
    m_sending_epoch  = 0;
    m_sending_upload = false;
    m_comboBox_printer->Enable();
    m_worker->wait_for_idle();

    if (wxIsBusy())
        wxEndBusyCursor();
    Enable_Send_Button(true);
    show_print_failed_info(false);

    m_status_bar->reset();
    if (m_simplebook->GetSelection() != 0) {
        m_simplebook->SetSelection(0);
    }
}

void SendToPrinterDialog::sending_mode()
{
    m_is_in_sending_mode = true;
    m_comboBox_printer->Disable();
    if (m_simplebook->GetSelection() != 1){
        m_simplebook->SetSelection(1);
        Layout();
        Fit();
    }
}

void SendToPrinterDialog::prepare(int print_plate_idx)
{
    m_print_plate_idx = print_plate_idx;
}

void SendToPrinterDialog::update_priner_status_msg(wxString msg, bool is_warning)
{
    auto colour = is_warning ? wxColour(0xFF, 0x6F, 0x00) : wxColour(0x6B, 0x6B, 0x6B);
    m_statictext_printer_msg->SetForegroundColour(colour);

    if (msg.empty()) {
        if (!m_statictext_printer_msg->GetLabel().empty()) {
            m_statictext_printer_msg->SetLabel(wxEmptyString);
            m_statictext_printer_msg->Hide();
            Layout();
            Fit();
        }
    } else {
        msg          = format_text(msg);

        auto str_new = msg.ToStdString();
        stripWhiteSpace(str_new);

        auto str_old = m_statictext_printer_msg->GetLabel().ToStdString();
        stripWhiteSpace(str_old);

        if (str_new != str_old) {
            if (m_statictext_printer_msg->GetLabel() != msg) {
                m_statictext_printer_msg->SetLabel(msg);
                const int wrap_width = FromDIP(400);
                m_statictext_printer_msg->Wrap(wrap_width);
                int line_count = 1;
                const wxString wrapped_label = m_statictext_printer_msg->GetLabel();
                for (size_t i = 0; i < wrapped_label.length(); ++i) {
                    if (wrapped_label[i] == '\n')
                        ++line_count;
                }
                wxCoord text_width = 0;
                wxCoord text_height = 0;
                m_statictext_printer_msg->GetTextExtent(msg, &text_width, &text_height);
                const int extent_line_count = text_width > 0 ?
                    std::max(1, (static_cast<int>(text_width) + wrap_width - 1) / wrap_width) : 1;
                line_count = std::max(line_count, extent_line_count);
                const int line_height = std::max(m_statictext_printer_msg->GetCharHeight(), static_cast<int>(text_height));
                const int min_height = std::max(m_statictext_printer_msg->GetBestSize().GetHeight(),
                                                line_count * line_height + FromDIP(2));
                m_statictext_printer_msg->SetMinSize(wxSize(wrap_width, min_height));
                m_statictext_printer_msg->SetMaxSize(wxDefaultSize);
                m_statictext_printer_msg->Show();
                Layout();
                Fit();
            }
        }
    }
}

void SendToPrinterDialog::update_print_status_msg(wxString msg, bool is_warning, bool is_printer_msg)
{
    if (is_printer_msg) {
        update_priner_status_msg(msg, is_warning);
    } else {
        update_priner_status_msg(wxEmptyString, false);
    }
}


void SendToPrinterDialog::init_bind()
{
    Bind(wxEVT_TIMER, &SendToPrinterDialog::on_timer, this);
    Bind(EVT_CLEAR_IPADDRESS, &SendToPrinterDialog::clear_ip_address_config, this);
}

void SendToPrinterDialog::init_timer()
{
    m_refresh_timer = new wxTimer();
    m_refresh_timer->SetOwner(this);
}

void SendToPrinterDialog::on_cancel(wxCloseEvent &event)
{
    m_worker->cancel_all();
    Reset();
    this->EndModal(wxID_CANCEL);
}

void SendToPrinterDialog::on_ok(wxCommandEvent &event)
{
    BOOST_LOG_TRIVIAL(info) << "print_job: on_ok to send !";
    m_is_canceled = false;
    Enable_Send_Button(false);
    if (m_is_in_sending_mode)
        return;

    int result = 0;
    if (m_printer_last_select.empty()) {
        return;
    }

    DeviceManager *dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;

    MachineObject *obj_ = dev->get_selected_machine();

    if (obj_ == nullptr) {
        m_printer_last_select = "";
        m_comboBox_printer->SetTextLabel("");
        return;
    }
    assert(obj_->get_dev_id() == m_printer_last_select);

    // With printer agents, a printer whose model does not match the printer preset is not sent to.
    bool close_dialog = false;
    if (!m_plater->confirm_print_target(this, *obj_, GetTitle(), close_dialog)) {
        if (close_dialog) {
            wxCloseEvent close;
            on_cancel(close);
        } else
            Enable_Send_Button(true);
        return;
    }

    const wxString agent_warning = wxGetApp().printer_agent_mismatch_warning(*obj_);
    if (!agent_warning.empty()) {
        MessageDialog dlg(this, agent_warning, _L("Send to Printer storage"), wxYES_NO | wxICON_WARNING);
        if (dlg.ShowModal() != wxID_YES) {
            Enable_Send_Button(true);
            return;
        }
    }

    const PrinterTransportContext context = obj_->make_transport_context();
    auto* network_agent = wxGetApp().getAgent();
    const auto live_printer_agent = network_agent ? network_agent->get_printer_agent() : nullptr;
    const auto owning_agent = context.agent ? context.agent : live_printer_agent;
    const bool supports_directories = owning_agent && owning_agent->supports_upload_directories();
    const bool lan_mode = obj_->is_lan_mode_printer();
    std::string upload_name = m_current_project_name.utf8_string();
    std::string upload_directory;
    if (!split_upload_path(upload_name, upload_directory,
            supports_directories && lan_mode)) {
        MessageDialog dialog(this, _L("Invalid upload path. Use a relative directory and a file name."), "", wxICON_WARNING | wxOK);
        dialog.ShowModal();
        Enable_Send_Button(true);
        return;
    }

    bool allow_abnormal_storage = upload_abnormal_storage_allowed();
    const bool single_file_upload = upload_directory.empty();
    const bool upload_capable = single_file_upload && context.agent != nullptr;
    const bool failed_discovery_fallback = upload_capable && m_upload_discovery == UploadDiscoveryState::Failed;
    SendUploadPlan plan = SendUploadPlan::SendJob;
    if (upload_capable) {
        plan = send_upload_plan(m_upload_discovery, m_upload_failure_action,
                                upload_send_job_storage_available(obj_, allow_abnormal_storage));
    }
    if (plan == SendUploadPlan::Blocked) {
        if (m_upload_discovery == UploadDiscoveryState::Pending) {
            show_status(PrintDialogStatus::PrintStatusConnecting);
        } else if (m_upload_discovery == UploadDiscoveryState::Failed) {
            show_status(upload_discovery_failure_status(m_upload_failure_action,
                                                        upload_send_job_storage_available(obj_, allow_abnormal_storage)));
            if (!m_upload_discovery_message.empty())
                update_print_status_msg(from_u8(m_upload_discovery_message), true, true);
        }
        return;
    }
    if (plan != SendUploadPlan::Upload && upload_capable && !m_selected_storage.empty()) {
        abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
        return;
    }
    const std::string selected_storage = plan == SendUploadPlan::Upload ? m_selected_storage : std::string();
    if (plan == SendUploadPlan::Upload) {
        if (!m_upload_session || m_upload_discovery != UploadDiscoveryState::Ready) {
            abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
            return;
        }
        if (!selected_storage.empty() && !selected_upload_storage_available(obj_, selected_storage, true)) {
            abort_sending_to_prepare(_L("Insert storage or free up space before sending to the printer."));
            return;
        }
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ", print_job: for send task, current printer id =  " << m_printer_last_select << std::endl;
    m_sending_dev_id     = context.dev_id;
    m_sending_generation = obj_->connection_generation();
    m_sending_agent      = owning_agent;
    m_sending_storage    = selected_storage;
    m_sending_epoch      = m_upload_epoch;
    m_sending_upload     = plan == SendUploadPlan::Upload;
    show_status(PrintDialogStatus::PrintStatusSending);

    m_status_bar->reset();
    m_status_bar->set_prog_block();
    m_status_bar->set_cancel_callback_fina([this]() {
        BOOST_LOG_TRIVIAL(info) << "print_job: enter canceled";
        m_worker->cancel_all();
        cancel_upload_session();
        m_is_canceled = true;
        wxCommandEvent* event = new wxCommandEvent(EVT_PRINT_JOB_CANCEL);
        wxQueueEvent(this, event);
    });

    if (m_is_canceled) {
        BOOST_LOG_TRIVIAL(info) << "send_job: m_is_canceled";
        //m_status_bar->set_status_text(task_canceled_text);
        return;
    }

    // enter sending mode
    sending_mode();

    if (wxGetApp().plater()->using_exported_file()) {
        m_plater->set_print_job_plate_idx(m_print_plate_idx);
        result = 0;
    }
     else {
         result = m_plater->send_gcode(m_print_plate_idx, [this](int export_stage, int current, int total, bool &cancel) {
             if (this->m_is_canceled) return;
             bool     cancelled = false;
             wxString msg       = _L("Preparing print job");
             m_status_bar->update_status(msg, cancelled, 10, true);
             m_export_3mf_cancel = cancel = cancelled;
         });
     }

    if (m_is_canceled || m_export_3mf_cancel) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": send progress 10";
        BOOST_LOG_TRIVIAL(info) << "send_job: m_export_3mf_cancel or m_is_canceled";
        //m_status_bar->set_status_text(task_canceled_text);
        return;
    }

    if (result < 0) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Abnormal print file data. Please slice again";
        wxString msg = _L("Abnormal print file data. Please slice again");
        m_status_bar->set_status_text(msg);
        return;
    }

    // export config 3mf if needed
    if(!wxGetApp().plater()->using_exported_file() && !lan_mode) {
            result = m_plater->export_config_3mf(m_print_plate_idx);
            if (result < 0) {
                BOOST_LOG_TRIVIAL(info) << "export_config_3mf failed, result = " << result;
                return;
            }
        }


    if (m_is_canceled || m_export_3mf_cancel) {
        BOOST_LOG_TRIVIAL(info) << "send_job: m_export_3mf_cancel or m_is_canceled";
        //m_status_bar->set_status_text(task_canceled_text);
        return;
    }

    // Reacquire the printer after export instead of reusing the pre-export pointer.
    MachineObject* target = dev->get_my_machine(m_sending_dev_id);
    if (!target || !upload_target_is_current(m_sending_dev_id, m_sending_agent, m_sending_generation)) {
        recover_from_sending_target_change();
        return;
    }

   /* std::string  file_name       = "";
	auto default_output_file    = wxGetApp().plater()->get_export_gcode_filename(".3mf");
    if (!default_output_file.empty()) {
		fs::path default_output_file_path = boost::filesystem::path(default_output_file.c_str());
		file_name = default_output_file_path.filename().string();
    }*/

    if (m_sending_upload) {
        const std::uint64_t                frozen_epoch      = m_sending_epoch;
        const std::string                  frozen_dev_id     = m_sending_dev_id;
        const std::weak_ptr<IPrinterAgent> frozen_agent      = m_sending_agent;
        const std::uint64_t                frozen_generation = m_sending_generation;
        const std::string                  frozen_storage    = m_sending_storage;
        auto frozen_session_current = [&]() {
            return m_upload_session && m_upload_discovery == UploadDiscoveryState::Ready &&
                   upload_binding_is_current(frozen_epoch, frozen_dev_id, frozen_agent, frozen_generation,
                                             m_upload_epoch, m_upload_dev_id, m_upload_agent, m_upload_generation) &&
                   upload_target_is_current(frozen_dev_id, frozen_agent, frozen_generation);
        };
        PrinterTransportContext upload_context = target->make_transport_context();
        const bool session_ready = upload_context.dev_id == frozen_dev_id &&
                                   upload_context.agent && upload_context.agent == frozen_agent.lock() &&
                                   frozen_session_current();
        const bool destination_available = frozen_storage.empty() ||
            selected_upload_storage_available(target, frozen_storage, true);
        upload_context.upload_progress = [this, token = std::weak_ptr<int>(m_token), frozen_agent, frozen_dev_id,
                                          frozen_epoch, frozen_generation](std::uint64_t sent, std::uint64_t total) {
            if (token.expired())
                return;
            CallAfter([this, token, frozen_agent, frozen_dev_id, frozen_epoch, frozen_generation, sent, total] {
                if (token.expired() ||
                    !upload_binding_is_current(frozen_epoch, frozen_dev_id, frozen_agent, frozen_generation,
                                               m_upload_epoch, m_upload_dev_id, m_upload_agent, m_upload_generation) ||
                    !upload_target_is_current(frozen_dev_id, frozen_agent, frozen_generation))
                    return;
                const int percent = total > 0 ? static_cast<int>(std::min<std::uint64_t>(99, sent * 100 / total)) : 0;
                bool      cancelled = false;
                wxString  msg = _L("Sending...");
                m_status_bar->update_status(msg, cancelled, 10 + static_cast<int>(std::floor(percent * 0.9)), true);
            });
        };
        PrintPrepareData print_data;
        m_plater->get_print_job_data(&print_data);
        const std::string project_name = m_current_project_name.utf8_string() + ".gcode.3mf";
        const std::string _3mf_path = wxGetApp().plater()->using_exported_file()
                                          ? wxGetApp().plater()->get_3mf_filename()
                                          : print_data._3mf_path.string();
        switch (start_selected_upload(m_upload_session.get(), upload_context, true, frozen_storage,
                                      session_ready, destination_available, _3mf_path, project_name)) {
        case SendUploadStart::UploadStarted:
            update_print_status_msg(wxEmptyString, false, false);
            {
                bool cancelled = false;
                wxString msg = _L("Sending...");
                m_status_bar->update_status(msg, cancelled, 10, true);
            }
            if (m_is_canceled)
                return;
            if (!frozen_session_current()) {
                abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
                return;
            }
            {
                MachineObject* current_target = dev->get_my_machine(m_sending_dev_id);
                if (!current_target || !upload_target_is_current(frozen_dev_id, frozen_agent, frozen_generation)) {
                    abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
                    return;
                }
                if (!frozen_storage.empty() &&
                    !selected_upload_storage_available(current_target, frozen_storage, true)) {
                    abort_sending_to_prepare(_L("Insert storage or free up space before sending to the printer."));
                    return;
                }
            }
            m_upload_session->upload(PrinterUploadProgress{}, [this, token = std::weak_ptr<int>(m_token), frozen_agent,
                                                               frozen_dev_id, frozen_epoch, frozen_generation](PrinterUploadOutcome outcome) {
                if (token.expired())
                    return;
                CallAfter([this, token, frozen_agent, frozen_dev_id, frozen_epoch, frozen_generation,
                           outcome = std::move(outcome)]() mutable {
                    if (token.expired() ||
                        !upload_binding_is_current(frozen_epoch, frozen_dev_id, frozen_agent, frozen_generation,
                                                   m_upload_epoch, m_upload_dev_id, m_upload_agent, m_upload_generation) ||
                        !upload_target_is_current(frozen_dev_id, frozen_agent, frozen_generation))
                        return;
                    cancel_upload_session();
                    if (m_is_canceled || outcome.state == PrinterUploadState::Cancelled)
                        return;
                    if (outcome.ok || outcome.state == PrinterUploadState::Succeeded) {
                        BOOST_LOG_TRIVIAL(info) << "send_job: upload session succeeded";
                        show_status(PrintDialogStatus::PrintStatusReadingFinished);
                        wxCommandEvent *evt = new wxCommandEvent(m_plater->get_send_finished_event());
                        evt->SetString(from_u8(m_current_project_name.utf8_string()));
                        wxQueueEvent(m_plater, evt);
                    } else {
                        BOOST_LOG_TRIVIAL(error) << "send_job: upload session failed";
                        show_status(PrintDialogStatus::PrintStatusPublicUploadFiled);
                        const wxString msg = outcome.message.empty() ? _L("Sending failed, please try again!")
                                                                     : from_u8(outcome.message);
                        update_print_status_msg(msg, false, true);
                    }
                });
            });
            BOOST_LOG_TRIVIAL(info) << "send_job: send print job";
            return;
        case SendUploadStart::AbortedTargetChanged:
            abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
            return;
        case SendUploadStart::AbortedStorageUnavailable:
            abort_sending_to_prepare(_L("Insert storage or free up space before sending to the printer."));
            return;
        case SendUploadStart::AbortedPrepareFailed:
            BOOST_LOG_TRIVIAL(info) << "send_job: upload session not prepared";
            abort_sending_to_prepare(_L("Sending failed, please try again!"));
            return;
        case SendUploadStart::UseSendJob:
            abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
            return;
        }
    } else if (m_upload_session || m_upload_discovery != UploadDiscoveryState::Idle) {
        BOOST_LOG_TRIVIAL(info) << "send_job: upload storage discovery unavailable, using send job";
    }
    if (failed_discovery_fallback) {
        if (!upload_binding_is_current(m_sending_epoch, m_sending_dev_id, m_sending_agent, m_sending_generation,
                                       m_upload_epoch, m_upload_dev_id, m_upload_agent, m_upload_generation) ||
            m_upload_discovery != UploadDiscoveryState::Failed ||
            m_upload_failure_action != PrinterUploadFailureAction::UseSendJob) {
            abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
            return;
        }
        target = dev->get_my_machine(m_sending_dev_id);
        if (!target || !upload_target_is_current(m_sending_dev_id, m_sending_agent, m_sending_generation)) {
            abort_sending_to_prepare(ParseErrorCode(SendToPrinterDialog::ERROR_PIPE));
            return;
        }
        allow_abnormal_storage = upload_abnormal_storage_allowed();
        if (send_upload_plan(m_upload_discovery, m_upload_failure_action,
                             upload_send_job_storage_available(target, allow_abnormal_storage)) != SendUploadPlan::SendJob) {
            abort_sending_to_prepare(_L("Insert storage or free up space before sending to the printer."));
            return;
        }
    }
    cancel_upload_session();

    {
        auto m_send_job           = std::make_unique<SendJob>(m_sending_dev_id);
        m_send_job->m_dev_ip      = target->get_dev_ip();
        m_send_job->m_access_code = target->get_access_code();


        BOOST_LOG_TRIVIAL(info) << "send_job: use ftp send job";


#if !BBL_RELEASE_TO_PUBLIC
        m_send_job->m_local_use_ssl_for_ftp  = wxGetApp().app_config->get("enable_ssl_for_ftp") == "true" ? true : false;
        m_send_job->m_local_use_ssl = wxGetApp().app_config->get("enable_ssl_for_mqtt") == "true" ? true : false;
#else
        m_send_job->m_local_use_ssl_for_ftp  = target->local_use_ssl_for_ftp;
        m_send_job->m_local_use_ssl = target->local_use_ssl;

#endif
        m_send_job->connection_type     = target->connection_type();
        m_send_job->cloud_print_only    = true;
        m_send_job->sdcard_state = target->GetStorage()->get_sdcard_state();
        m_send_job->has_sdcard = allow_abnormal_storage
            ? (m_send_job->sdcard_state == DevStorage::SdcardState::HAS_SDCARD_NORMAL
               || m_send_job->sdcard_state == DevStorage::SdcardState::HAS_SDCARD_ABNORMAL)
            : m_send_job->sdcard_state == DevStorage::SdcardState::HAS_SDCARD_NORMAL;
        m_send_job->set_project_name(upload_name);
        m_send_job->m_ftp_folder = upload_directory;

        enable_prepare_mode = false;

        m_send_job->on_check_ip_address_fail([this, token = std::weak_ptr(m_token)](int result) {
             CallAfter([token, this] {
                if (token.expired()) { return; }
                SendFailedConfirm sfcDlg;
                auto res = sfcDlg.ShowModal();
                m_status_bar->cancel();

                if (res == wxYES) {
                    wxQueueEvent(m_button_ensure, new wxCommandEvent(wxEVT_BUTTON));
                } else if (res == wxAPPLY) {
                    wxCommandEvent *evt = new wxCommandEvent(EVT_CLEAR_IPADDRESS);
                    wxQueueEvent(this, evt);
                    wxGetApp().show_ip_address_enter_dialog();
                }
            });
        });

        if (target->is_lan_mode_printer()) {
            m_send_job->set_check_mode();
            m_send_job->check_and_continue();
        }
        replace_job(*m_worker, std::move(m_send_job));
    }

    BOOST_LOG_TRIVIAL(info) << "send_job: send print job";
}

void SendToPrinterDialog::clear_ip_address_config(wxCommandEvent& e)
{
    enable_prepare_mode = true;
    prepare_mode();
}

void SendToPrinterDialog::update_user_machine_list()
{
    NetworkAgent* m_agent = wxGetApp().getAgent();
    const std::string provider = wxGetApp().get_printer_cloud_provider();
    if (m_agent && m_agent->is_user_login(provider)) {
        boost::thread get_print_info_thread = Slic3r::create_thread([this, token = std::weak_ptr<int>(m_token), provider] {
            NetworkAgent* agent = wxGetApp().getAgent();
            unsigned int http_code;
            std::string body;
            int result = agent->get_user_print_info(&http_code, &body, provider);
            CallAfter([token, this, result, body] {
                if (token.expired()) {return;}
                if (result == 0) {
                    m_print_info = body;
                }
                else {
                    m_print_info = "";
                }
                wxCommandEvent event(EVT_UPDATE_USER_MACHINE_LIST);
                event.SetEventObject(this);
                wxPostEvent(this, event);
            });
        });
    } else {
        wxCommandEvent event(EVT_UPDATE_USER_MACHINE_LIST);
        event.SetEventObject(this);
        wxPostEvent(this, event);
    }
}

void SendToPrinterDialog::on_refresh(wxCommandEvent &event)
{
    wxDateTime now     = wxDateTime::Now();
    wxTimeSpan elapsed = now - m_last_refresh_time;

    if (elapsed.GetMilliseconds() < 500) return;

    m_last_refresh_time = now;

    BOOST_LOG_TRIVIAL(info) << "m_printer_last_select: on_refresh";
    show_status(PrintDialogStatus::PrintStatusRefreshingMachineList);
    update_user_machine_list();
}

void SendToPrinterDialog::on_print_job_cancel(wxCommandEvent &evt)
{
    BOOST_LOG_TRIVIAL(info) << "print_job: canceled";
    show_status(PrintDialogStatus::PrintStatusSendingCanceled);
    // enter prepare mode
    prepare_mode();
}

bool  SendToPrinterDialog::is_timeout()
{
    if (timeout_count > 15 * 1000 / LIST_REFRESH_INTERVAL) {
        return true;
    }
    return false;
}

void  SendToPrinterDialog::reset_timeout()
{
    timeout_count = 0;
}

void SendToPrinterDialog::update_user_printer()
{
    Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;

    // update user print info
    if (!m_print_info.empty()) {
        dev->parse_user_print_info(m_print_info);
        m_print_info = "";
    }

    // clear machine list
    m_list.clear();
    m_comboBox_printer->Clear();
    wxArrayString                         machine_list_name;
    std::map<std::string, MachineObject*> option_list;

    option_list = dev->get_selectable_machine_list();

    for (auto it = option_list.begin(); it != option_list.end(); it++) {
        if (it->second && (it->second->is_online() || it->second->is_connected())) {
            m_list.push_back(it->second);
        }
    }
    // Printers that share a name keep separate entries, ordered by device id.
    std::stable_sort(m_list.begin(), m_list.end(),
                     [](const MachineObject* a, const MachineObject* b) { return a->get_dev_name() < b->get_dev_name(); });
    for (const MachineObject* obj : m_list)
        machine_list_name.Add(get_shown_printer_name(obj));

    m_comboBox_printer->Set(machine_list_name);

    MachineObject* obj = dev->get_selected_machine();
    if (!obj) {
        dev->load_last_machine();
        obj = dev->get_selected_machine();
    }

    if (obj) {
        m_printer_last_select = obj->get_dev_id();
    } else {
        m_printer_last_select = "";
    }

    if (m_list.size() > 0) {
        // select a default machine
        if (m_printer_last_select.empty()) {
            // With every agent's printers listed, the first of the preset's agent, so the default pick does
            // not connect a printer of another agent when the preset's agent has one online. A printer whose
            // agent is only assumed is listed, but only the user's own choice selects it.
            auto pick = std::find_if(m_list.begin(), m_list.end(), [dev](const MachineObject* o) { return dev->can_auto_select(*o); });
            if (pick != m_list.end() && dev->cross_agent_selection()) {
                const std::string preset_agent_id = wxGetApp().preset_printer_agent_id();
                const auto        own = std::find_if(m_list.begin(), m_list.end(),
                                                     [&preset_agent_id](const MachineObject* o) { return o->printer_agent_id == preset_agent_id; });
                if (own != m_list.end())
                    pick = own;
            }
            if (pick != m_list.end()) {
                m_printer_last_select = (*pick)->get_dev_id();
                m_comboBox_printer->SetSelection(static_cast<int>(pick - m_list.begin()));
                wxCommandEvent event(wxEVT_COMBOBOX);
                event.SetEventObject(m_comboBox_printer);
                wxPostEvent(m_comboBox_printer, event);
            }
        }
        for (auto i = 0; i < m_list.size(); i++) {
            if (m_list[i]->get_dev_id() == m_printer_last_select) {
                m_comboBox_printer->SetSelection(i);
                wxCommandEvent event(wxEVT_COMBOBOX);
                event.SetEventObject(m_comboBox_printer);
                wxPostEvent(m_comboBox_printer, event);
            }
        }
    }
    else {
        m_printer_last_select = "";
        m_comboBox_printer->SetValue(_L("No available printers"));
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "for send task, current printer id =  " << m_printer_last_select << std::endl;
}

void SendToPrinterDialog::update_printer_combobox(wxCommandEvent &event)
{
    show_status(PrintDialogStatus::PrintStatusInit);
    update_user_printer();
}

void SendToPrinterDialog::on_timer(wxTimerEvent &event)
{
    update_show_status();
}

void SendToPrinterDialog::on_selection_changed(wxCommandEvent &event)
{
    /* reset timeout and reading printer info */
    //m_status_bar->reset();
    timeout_count      = 0;

    auto selection = m_comboBox_printer->GetSelection();
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;

    Reset();

    MachineObject* obj = nullptr;
    for (int i = 0; i < m_list.size(); i++) {
        if (i == selection) {
            m_printer_last_select = m_list[i]->get_dev_id();
            obj = m_list[i];
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "for send task, current printer id =  " << m_printer_last_select << std::endl;
            break;
        }
    }

    if (obj && !obj->get_lan_mode_connection_state()) {
        // The requests go through the printer's own agent: a printer of another agent is selected,
        // which makes its agent live, before it is asked.
        const bool agent_live = !dev->cross_agent_selection() || obj->printer_agent_id == dev->get_current_printer_agent_id();
        auto request_state = [obj] {
            obj->command_get_version();
            obj->command_request_push_all();
        };
        if (agent_live)
            request_state();
        bool selected = true;
        if (!dev->get_selected_machine()) {
            selected = dev->set_selected_machine(m_printer_last_select);

        }else if (dev->get_selected_machine()->get_dev_id() != m_printer_last_select) {
            update_storage_list({});
            selected = dev->set_selected_machine(m_printer_last_select);
        }
        if (!agent_live && selected)
            request_state();
    }
    else {
        BOOST_LOG_TRIVIAL(error) << "on_selection_changed dev_id not found";
        return;
    }

    m_pull_filament_pending = true;
    update_show_status();
}

void SendToPrinterDialog::update_show_status()
{
    if (m_is_in_sending_mode && !upload_target_is_current(m_sending_dev_id, m_sending_agent, m_sending_generation)) {
        recover_from_sending_target_change();
        return;
    }
    NetworkAgent* agent = Slic3r::GUI::wxGetApp().getAgent();
    DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!agent) return;
    if (!dev) return;
    const std::string provider = wxGetApp().get_printer_cloud_provider();
    MachineObject* obj_ = dev->get_my_machine(m_printer_last_select);

    if (!obj_) {
        if (agent) {
            if (agent->is_user_login(provider)) {
                show_status(PrintDialogStatus::PrintStatusInvalidPrinter);
            }
        }
        return;
    }

    /* check cloud machine connections */
    if (!obj_->is_lan_mode_printer()) {
        if (!agent->is_server_connected(provider)) {
            show_status(PrintDialogStatus::PrintStatusConnectingServer);
            reset_timeout();
            return;
        }
    }

    // Creality K-series printers report nothing until asked, and MachineObject::is_info_ready()
    // counts those status pushes, so ask before waiting for readiness.
    if (m_pull_filament_pending && agent->needs_status_pull_before_ready()) {
        m_pull_filament_pending = false;
        if (agent->get_filament_sync_mode() == FilamentSyncMode::pull) {
            wxBusyCursor busy;
            agent->fetch_filament_info(obj_->get_dev_id());
        }
    }

    if (!obj_->is_info_ready()) {
        if (is_timeout()) {
            show_status(PrintDialogStatus::PrintStatusReadingTimeout);
            return;
        }
        else {
            timeout_count++;
            show_status(PrintDialogStatus::PrintStatusReading);
            return;
        }
        return;
    }

    reset_timeout();

    // reading done
    if (m_plater->print_to_blocked(*obj_) || wxGetApp().is_blocking_printing(obj_)) {
        show_status(PrintDialogStatus::PrintStatusUnsupportedPrinter);
        return;
    }
    else if (obj_->is_in_upgrading()) {
        show_status(PrintDialogStatus::PrintStatusInUpgrading);
        return;
    }
    else if (obj_->is_system_printing()) {
        show_status(PrintDialogStatus::PrintStatusInSystemPrinting);
        return;
    }

    // check sdcard when if lan mode printer
   /* if (obj_->is_lan_mode_printer()) {
    }*/
    if (!obj_->is_support_send_to_sdcard) {
        show_status(PrintDialogStatus::PrintStatusNotSupportedSendToSDCard);
        return;
    }

    if (!m_is_in_sending_mode)
    {
        const PrinterTransportContext context = obj_->make_transport_context();
        std::string name = m_current_project_name.utf8_string();
        std::string directory;
        const bool supports_directories = context.agent && context.agent->supports_upload_directories();
        const bool single_file = split_upload_path(name, directory, supports_directories && obj_->is_lan_mode_printer()) &&
                                 directory.empty();
        const std::uint64_t generation = obj_->connection_generation();
        const bool same_target = !m_upload_dev_id.empty() && m_upload_dev_id == context.dev_id &&
                                 m_upload_agent.lock() == context.agent && m_upload_generation == generation;

        if (!single_file || !context.agent) {
            if (m_upload_session || m_upload_discovery != UploadDiscoveryState::Idle)
                cancel_upload_session();
            if (obj_->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD) {
                show_status(PrintDialogStatus::PrintStatusNoSdcard);
                return;
            }
            show_status(PrintDialogStatus::PrintStatusReadingFinished);
            return;
        }

        if (!same_target && (m_upload_session || m_upload_discovery != UploadDiscoveryState::Idle))
            cancel_upload_session();

        switch (m_upload_discovery) {
        case UploadDiscoveryState::Pending:
            show_status(PrintDialogStatus::PrintStatusConnecting);
            return;
        case UploadDiscoveryState::Ready:
            if (m_upload_session) {
                refresh_storage_list(obj_);
                const bool any_available = std::any_of(m_upload_destinations.begin(), m_upload_destinations.end(),
                                                       [](const UploadDestination& destination) { return destination.available; });
                if (!any_available) {
                    show_status(PrintDialogStatus::PrintStatusNoSdcard);
                    return;
                }
                show_status(PrintDialogStatus::PrintStatusReadingFinished);
                return;
            }
            cancel_upload_session();
            break;
        case UploadDiscoveryState::Failed: {
            const PrintDialogStatus status = upload_discovery_failure_status(
                m_upload_failure_action, upload_send_job_storage_available(obj_, upload_abnormal_storage_allowed()));
            show_status(status);
            if (!m_upload_discovery_message.empty() && status != PrintDialogStatus::PrintStatusNoSdcard)
                update_print_status_msg(from_u8(m_upload_discovery_message), true, true);
            return;
        }
        case UploadDiscoveryState::Unsupported:
            if (obj_->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD) {
                show_status(PrintDialogStatus::PrintStatusNoSdcard);
                return;
            }
            show_status(PrintDialogStatus::PrintStatusReadingFinished);
            return;
        case UploadDiscoveryState::Idle:
            break;
        }

        std::shared_ptr<IPrinterUploadSession> session = context.agent->create_upload_session(context);
        if (!session) {
            cancel_upload_session();
            m_upload_discovery = UploadDiscoveryState::Unsupported;
            m_upload_failure_action = PrinterUploadFailureAction::Stop;
            m_upload_agent = context.agent;
            m_upload_dev_id = context.dev_id;
            m_upload_generation = generation;
            if (obj_->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD) {
                show_status(PrintDialogStatus::PrintStatusNoSdcard);
                return;
            }
            show_status(PrintDialogStatus::PrintStatusReadingFinished);
            return;
        }

        update_storage_list({});
        m_upload_session    = std::move(session);
        m_upload_agent      = context.agent;
        m_upload_dev_id     = context.dev_id;
        m_upload_generation = generation;
        m_upload_discovery  = UploadDiscoveryState::Pending;
        m_upload_failure_action = PrinterUploadFailureAction::Stop;
        m_upload_discovery_message.clear();
        const std::uint64_t                epoch      = ++m_upload_epoch;
        const std::weak_ptr<IPrinterAgent> weak_agent = context.agent;
        const std::string                  dev_id     = context.dev_id;
        show_status(PrintDialogStatus::PrintStatusConnecting);
        const bool dispatched = m_upload_session->discover_storages(
            context, [this, token = std::weak_ptr<int>(m_token), weak_agent, dev_id, epoch, generation](PrinterUploadStorageList result) {
                if (token.expired())
                    return;
                CallAfter([this, token, weak_agent, dev_id, epoch, generation, result = std::move(result)]() mutable {
                    if (token.expired())
                        return;
                    apply_upload_storage_discovery(result, dev_id, weak_agent, generation, epoch);
                });
            });
        if (!dispatched) {
            cancel_upload_session();
            m_upload_discovery = UploadDiscoveryState::Unsupported;
            m_upload_failure_action = PrinterUploadFailureAction::Stop;
            m_upload_agent = weak_agent;
            m_upload_dev_id = dev_id;
            m_upload_generation = generation;
            if (obj_->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD) {
                show_status(PrintDialogStatus::PrintStatusNoSdcard);
                return;
            }
            show_status(PrintDialogStatus::PrintStatusReadingFinished);
            return;
        }
    }
}

void SendToPrinterDialog::Enable_Refresh_Button(bool en)
{
    if (!en) {
        if (m_button_refresh->IsEnabled()) {
            m_button_refresh->Disable(); // ORCA no need to set colors again
        }
    } else {
        if (!m_button_refresh->IsEnabled()) {
            m_button_refresh->Enable(); // ORCA no need to set colors again
        }
    }
}

void SendToPrinterDialog::show_status(PrintDialogStatus status, std::vector<wxString> params)
{
    if (m_print_status != status)
        BOOST_LOG_TRIVIAL(info) << "select_machine_dialog: show_status = " << status;
    else
        return;
	m_print_status = status;

	// m_comboBox_printer
	if (status == PrintDialogStatus::PrintStatusRefreshingMachineList)
		m_comboBox_printer->Disable();
	else
		m_comboBox_printer->Enable();


    //connecting
    if(status == PrintDialogStatus::PrintStatusConnecting)
    {
        m_connecting_printer_msg->SetLabel(_L("Try to connect"));
        update_print_status_msg(wxEmptyString, true, true);
        m_connecting_panel->Show();
        m_animaicon->Play();

        Layout();
        Enable_Send_Button(false);
        Enable_Refresh_Button(false);
        return;

    } else if (status == PrintDialogStatus::PrintStatusReconnecting) {
        m_connecting_printer_msg->SetLabel(_L("Connection failed. Click the icon to retry"));
            update_print_status_msg(wxEmptyString, true, true);
            m_connecting_panel->Show();
            m_animaicon->Stop();
            m_animaicon->ShowEnabledIcon();

            Layout();
            Enable_Send_Button(false);
            Enable_Refresh_Button(true);
            return;
    }
    else {
        m_connecting_panel->Hide();
    }


	// m_panel_warn m_simplebook
	if (status == PrintDialogStatus::PrintStatusSending) {
		sending_mode();
	}

	// other
	if (status == PrintDialogStatus::PrintStatusInit) {
		update_print_status_msg(wxEmptyString, false, false);
		Enable_Send_Button(false);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusInvalidPrinter) {
		update_print_status_msg(wxEmptyString, true, true);
		Enable_Send_Button(false);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusConnectingServer) {
		wxString msg_text = _L("Connecting to server...");
		update_print_status_msg(msg_text, true, true);
		Enable_Send_Button(true);
		Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusReading) {
        wxString msg_text = _L("Synchronizing device information...");
        update_print_status_msg(msg_text, false, true);
        Enable_Send_Button(false);
        Enable_Refresh_Button(false);
    } else if (status == PrintDialogStatus::PrintStatusReadingFinished) {
		update_print_status_msg(wxEmptyString, false, true);
		Enable_Send_Button(true);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusReadingTimeout) {
		wxString msg_text = _L("Synchronizing device information timed out.");
		update_print_status_msg(msg_text, true, true);
		Enable_Send_Button(true);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusInUpgrading) {
		wxString msg_text = _L("Cannot send print tasks when an update is in progress");
		update_print_status_msg(msg_text, true, true);
		Enable_Send_Button(false);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusUnsupportedPrinter) {
        wxString msg_text = _L("The selected printer is incompatible with the chosen printer presets.");
        DeviceManager* dev = wxGetApp().getDeviceManager();
        if (MachineObject* obj = dev != nullptr ? dev->get_selected_machine() : nullptr; obj != nullptr && m_plater->print_to_blocked(*obj))
            msg_text = m_plater->print_block_status(*obj);
        update_print_status_msg(msg_text, true, true);
        Enable_Send_Button(true);
        Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusRefreshingMachineList) {
		update_print_status_msg(wxEmptyString, false, true);
		Enable_Send_Button(false);
		Enable_Refresh_Button(false);
	} else if (status == PrintDialogStatus::PrintStatusSending) {
		Enable_Send_Button(false);
		Enable_Refresh_Button(false);
	} else if (status == PrintDialogStatus::PrintStatusSendingCanceled) {
		Enable_Send_Button(true);
		Enable_Refresh_Button(true);
	} else if (status == PrintDialogStatus::PrintStatusNoSdcard) {
		wxString msg_text = _L("Insert storage or free up space before sending to the printer.");
		update_print_status_msg(msg_text, true, true);
		Enable_Send_Button(false);
		Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusNotOnTheSameLAN) {
        wxString msg_text = _L("The printer is required to be on the same LAN as Orca Slicer.");
        update_print_status_msg(msg_text, true, true);
        Enable_Send_Button(false);
        Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusNotSupportedSendToSDCard) {
        wxString msg_text = _L("The printer does not support sending to printer storage.");
        update_print_status_msg(msg_text, true, true);
        Enable_Send_Button(false);
        Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusPublicInitFailed) {
        wxString msg_text = _L(
            "Failed to initialize the printer file transfer. Please check the connection and try again.");
        update_print_status_msg(msg_text, true, true);
        Enable_Send_Button(false);
        Enable_Refresh_Button(true);
    } else if (status == PrintDialogStatus::PrintStatusPublicUploadFiled) {
        prepare_mode();
        Enable_Send_Button(true);
        Enable_Refresh_Button(true);
    }
    else {
		Enable_Send_Button(true);
		Enable_Refresh_Button(true);
    }
}


void SendToPrinterDialog::Enable_Send_Button(bool en)
{
    if (!en) {
        if (m_button_ensure->IsEnabled()) {
            m_button_ensure->Disable();
            m_storage_panel->Hide();
        }
    } else {
        if (!m_button_ensure->IsEnabled()) {
            m_button_ensure->Enable();
            m_storage_panel->Show();
        }
    }
}

void SendToPrinterDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    m_button_refresh->Rescale(); // ORCA
    m_button_ensure->Rescale(); // ORCA
    m_status_bar->msw_rescale();
    m_thumbnailPanel->msw_rescale(); // ORCA
    m_rename_button->Rescale(); // ORCA
    m_comboBox_printer->Rescale(); // ORCA
    m_img_time->SetBitmap(create_scaled_bitmap("print-time", this, 18)); // ORCA
    m_img_weight->SetBitmap(create_scaled_bitmap("print-weight", this, 18)); // ORCA
    m_img_completed->SetBitmap(create_scaled_bitmap("completed", m_panel_finish, 25)); // ORCA
    for (RadioBox* radio : m_storage_radioBox) radio->Rescale(); // ORCA
    Fit();
    Refresh();
}

void SendToPrinterDialog::set_default()
{
    //project name
    m_rename_switch_panel->SetSelection(0);

    wxString filename = m_plater->get_export_gcode_filename("", true, m_print_plate_idx == PLATE_ALL_IDX ? true : false);

    if (m_print_plate_idx == PLATE_ALL_IDX && filename.empty()) {
        filename = _L("Untitled");
    }

    if (filename.empty()) {
        filename = m_plater->get_export_gcode_filename("", true);
        if (filename.empty()) filename = _L("Untitled");
    }

    fs::path filename_path(filename.c_str());
    m_current_project_name = from_path(filename_path.filename());

    //unsupported character filter
    m_current_project_name = from_u8(filter_characters(m_current_project_name.ToUTF8().data(), "<>[]:/\\|?*\""));

    m_rename_text->SetLabelText(m_current_project_name);
    m_rename_normal_panel->Layout();

    enable_prepare_mode = true;
    prepare_mode();

    //clear combobox
    m_list.clear();
    m_comboBox_printer->Clear();
    m_printer_last_select = "";
    m_print_info = "";
    m_comboBox_printer->SetValue(wxEmptyString);
    m_comboBox_printer->Enable();
    // rset status bar
    m_status_bar->reset();

    NetworkAgent* agent = wxGetApp().getAgent();
    if (agent) {
        if (agent->is_user_login(wxGetApp().get_printer_cloud_provider())) {
            show_status(PrintDialogStatus::PrintStatusInit);
        }
    }

    // thumbmail
    //wxBitmap bitmap;
    ThumbnailData &data   = m_plater->get_partplate_list().get_curr_plate()->thumbnail_data;
    if (data.is_valid()) {
        wxImage image(data.width, data.height);
        image.InitAlpha();
        for (unsigned int r = 0; r < data.height; ++r) {
            unsigned int rr = (data.height - 1 - r) * data.width;
            for (unsigned int c = 0; c < data.width; ++c) {
                unsigned char *px = (unsigned char *) data.pixels.data() + 4 * (rr + c);
                image.SetRGB((int) c, (int) r, px[0], px[1], px[2]);
                image.SetAlpha((int) c, (int) r, px[3]);
            }
        }
        m_thumbnailPanel->set_thumbnail(image);
    } else {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " : thumbnail_data invalid." << "current plater: " << m_plater->get_partplate_list().get_curr_plate_index();
    }

    std::vector<std::string> materials;
    std::vector<std::string> display_materials;
    {
        auto preset_bundle = wxGetApp().preset_bundle;
        for (auto filament_name : preset_bundle->filament_presets) {
            for (auto iter = preset_bundle->filaments.lbegin(); iter != preset_bundle->filaments.end(); iter++) {
                if (filament_name.compare(iter->name) == 0) {
                    std::string display_filament_type;
                    std::string filament_type = iter->config.get_filament_type(display_filament_type);
                    display_materials.push_back(display_filament_type);
                    materials.push_back(filament_type);
                }
            }
        }
    }

    m_scrollable_region->Layout();
    m_scrollable_region->Fit();
    Layout();
    Fit();


    wxSize screenSize = wxGetDisplaySize();
    auto dialogSize = this->GetSize();


    // basic info
    auto       aprint_stats = m_plater->get_partplate_list().get_current_fff_print().print_statistics();
    wxString   time;
    PartPlate *plate = m_plater->get_partplate_list().get_curr_plate();
    if (plate) {
        if (plate->get_slice_result()) { time = wxString::Format("%s", short_time(get_time_dhms(plate->get_slice_result()->print_statistics.modes[0].time))); }
    }

    char weight[64];
    if (wxGetApp().app_config->get("use_inches") == "1") {
        ::sprintf(weight, "%.2f%s", aprint_stats.total_weight * 0.035274, L_CONTEXT("oz", "ounce")); // ORCA remove spacing before text
    }else{
        ::sprintf(weight, "%.2f%s", aprint_stats.total_weight, L_CONTEXT("g", "gram")); // ORCA remove spacing before text
    }

    m_stext_time->SetLabel(time);
    m_stext_weight->SetLabel(weight);
}

bool SendToPrinterDialog::Show(bool show)
{
    show_status(PrintDialogStatus::PrintStatusInit);

    // set default value when show this dialog
    if (show) {
        update_storage_list({});
        set_default();
        update_user_machine_list();
        Reset();
        m_pull_filament_pending = true;
        m_refresh_timer->Start(LIST_REFRESH_INTERVAL);

    } else {
        m_refresh_timer->Stop();
    }

    Layout();
    Fit();
    if (show) { CenterOnParent(); }

    return DPIDialog::Show(show);
}

void SendToPrinterDialog::cancel_upload_session()
{
    ++m_upload_epoch;
    if (m_upload_session) {
        m_upload_session->cancel();
        m_upload_session.reset();
    }
    m_upload_agent.reset();
    m_upload_dev_id.clear();
    m_upload_generation = 0;
    m_upload_discovery = UploadDiscoveryState::Idle;
    m_upload_failure_action = PrinterUploadFailureAction::Stop;
    m_upload_discovery_message.clear();
    m_upload_destinations.clear();
    update_storage_list({});
}

void SendToPrinterDialog::Reset()
{
    cancel_upload_session();
}

SendToPrinterDialog::~SendToPrinterDialog()
{
    m_token.reset();
    cancel_upload_session();
    delete m_refresh_timer;
}

}
}
