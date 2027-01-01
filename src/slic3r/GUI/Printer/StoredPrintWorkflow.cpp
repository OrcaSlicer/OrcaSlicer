#include "StoredPrintWorkflow.hpp"

#include "PrinterFileSystem.h"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevStorage.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ProgressDialog.hpp"
#include "slic3r/GUI/format.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

#include <cstddef>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/PrintConfig.hpp>
#include "libslic3r/Semver.hpp"

#include <boost/algorithm/string/predicate.hpp>

#include <vector>
#include <memory>
#include <slic3r/GUI/Printer/PrinterStorageTypes.hpp>
#include <optional>
#include <string>
#include <slic3r/GUI/PrePrintChecker.hpp>
#include <wx/app.h>
#include <wx/progdlg.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <wx/toplevel.h>
#include <wx/timer.h>
#include <wx/window.h>

#include <functional>
#include <sstream>
#include <utility>

namespace Slic3r {
namespace GUI {

namespace {

struct MediaProgressDialog : ProgressDialog
{
    MediaProgressDialog(wxString title, wxWindow * parent, std::function<void()> cancel)
        : ProgressDialog(title, "", 100, parent, wxPD_NO_PROGRESS | wxPD_APP_MODAL | wxPD_CAN_ABORT)
        , m_cancel(cancel) {}
    void OnCancel() override{m_cancel(); }
    std::function<void()> m_cancel;
};

// Asks which plate of a stored project to print, when the project holds G-code for several.
class PlatePickDialog : public DPIDialog
{
public:
    PlatePickDialog(wxWindow* parent, const wxString& file, const std::vector<int>& plates)
        : DPIDialog(parent, wxID_ANY, _L("Print file"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX), m_plates(plates)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        // TRN %1% is the name of a sliced project stored on the printer.
        auto* label = new ::Label(this, format_wxstr(_L("Which plate of '%1%' do you want to print?"), file));
        label->Wrap(FromDIP(320));
        m_choice = new ::ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(320), -1), 0, nullptr, wxCB_READONLY);
        m_choice->SetName("plate");
        for (const int plate : plates)
            // TRN %1% is the number of a plate of the project, counted from 1.
            m_choice->Append(format_wxstr(_L("Plate %1%"), plate));
        m_choice->SetSelection(0);
        sizer->Add(label, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
        sizer->Add(m_choice, 0, wxEXPAND | wxALL, FromDIP(12));
        auto* btns = new DialogButtons(this, {"OK", "Cancel"});
        btns->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
        btns->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        sizer->Add(btns, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

    int plate() const
    {
        const int at = m_choice->GetSelection();
        return at >= 0 && at < int(m_plates.size()) ? m_plates[at] : m_plates.front();
    }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        m_choice->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

private:
    std::vector<int> m_plates;
    ::ComboBox*      m_choice = nullptr;
};

} // namespace

StoredPrintWorkflow::StoredPrintWorkflow(wxWindow* parent, StoredPrintWorkflowHost host)
    : m_parent(parent)
    , m_host(std::move(host))
{
    m_print_check_timer.SetOwner(this);
    Bind(wxEVT_TIMER, &StoredPrintWorkflow::onPrintCheckTimer, this, m_print_check_timer.GetId());
}

StoredPrintWorkflow::~StoredPrintWorkflow()
{
    Cancel();
    Unbind(wxEVT_TIMER, &StoredPrintWorkflow::onPrintCheckTimer, this, m_print_check_timer.GetId());
    m_print_check_timer.Stop();
}

void StoredPrintWorkflow::Cancel()
{
    // Invalidate every outstanding answer before tearing down what it may still reach.
    m_token = std::make_shared<int>(0);
    m_print_check_timer.Stop();
    if (m_legacy_pending && m_legacy_files)
        m_legacy_files->FetchModelCancel();
    m_legacy_pending = false;
    m_legacy_files.reset();
    if (m_progress_dialog) {
        m_progress_dialog->Destroy();
        m_progress_dialog = nullptr;
    }
    m_print_check_files.reset();
    m_print_plates_pending   = false;
    m_print_check_deleting   = false;
    m_print_check_elapsed_ms = 0;
}

void StoredPrintWorkflow::Start(size_t index)
{
    auto fs = m_host.files();
    if (!fs || fs->GetFileType() != PrinterFileSystem::F_MODEL || index >= fs->GetCount())
        return;
    const PrinterFileSystem::File &file = fs->GetFile(index);
    if (!fs->IsPrintable(file))
        return;
    const PrinterStorageCapabilities &caps = m_host.capabilities();
    switch (caps.stored_print) {
    case StoredPrintMode::StoredPath:
        if (boost::iends_with(file.path, ".gcode.3mf") && !caps.files.metadata)
            return;
        printStoredFile(index);
        return;
    case StoredPrintMode::ModelArchive:
        if (!caps.files.read)
            return;
        fetchModelArchive(index);
        return;
    case StoredPrintMode::NoPrint:
        return;
    }
}

void StoredPrintWorkflow::fetchModelArchive(size_t index)
{
    auto                            fs   = m_host.files();
    const PrinterStorageCapabilities &caps = m_host.capabilities();
    if (!fs || caps.stored_print != StoredPrintMode::ModelArchive || !caps.files.read ||
        fs->GetFileType() != PrinterFileSystem::F_MODEL || index >= fs->GetCount() ||
        m_progress_dialog || m_legacy_pending)
        return;
    if (!fs->IsPrintable(fs->GetFile(index)))
        return;
    const std::vector<PrinterFileSystem::FileIdentity> captured = fs->CaptureFiles(index);
    if (captured.size() != 1)
        return;
    const PrinterFileSystem::FileIdentity identity = captured.front();
    const std::weak_ptr<int> token(m_token);
    auto dlg = new MediaProgressDialog(_L_CONTEXT("Print", "Verb"), m_parent, [fs] { fs->FetchModelCancel(); });
    m_progress_dialog = dlg;
    m_legacy_pending  = true;
    m_legacy_files    = fs;
    const bool keep_going = dlg->Update(0, _L("Fetching model information..."));
    if (token.expired())
        return; // Cancel() closed the dialog and ended this fetch.
    if (!keep_going || dlg->WasCanceled()) {
        fs->FetchModelCancel();
        if (m_progress_dialog == dlg) {
            m_progress_dialog = nullptr;
            dlg->Destroy();
        }
        m_legacy_pending = false;
        m_legacy_files.reset();
        return;
    }
    // The listing may have reordered or changed while the progress dialog yielded: resolve the
    // captured file immediately before fetching, not only when it was captured.
    const std::optional<size_t> resolved = fs->ResolveFile(identity);
    if (!resolved) {
        if (m_progress_dialog == dlg) {
            m_progress_dialog = nullptr;
            dlg->Destroy();
        }
        m_legacy_pending = false;
        m_legacy_files.reset();
        return;
    }
    const PrinterFileSystem *fs_identity = fs.get();
    if (!fs->FetchModel(*resolved, [this, token, fs_identity, dlg, identity](int result, std::string const &data) {
        if (token.expired() || !m_legacy_pending)
            return;
        m_legacy_pending = false;
        m_legacy_files.reset();
        if (m_progress_dialog == dlg) {
            m_progress_dialog = nullptr;
            dlg->Destroy();
        }
        if (result == PrinterFileSystem::ERROR_CANCEL || token.expired())
            return;
        auto current_fs = m_host.files();
        if (!current_fs || current_fs.get() != fs_identity)
            return;
        // The list may have changed while the archive was fetched: resolve the captured file
        // before reading its name and path or allocating anything from the archive.
        const std::optional<size_t> current = current_fs->ResolveFile(identity);
        if (!current || token.expired() || m_host.files() != current_fs)
            return;
        if (result != 0) {
            wxString msg = data.empty() ? _L("Failed to fetch model information from printer.") :
                                          from_u8(data);
            CallAfter([this, token, fs_identity, msg] {
                auto current = m_host.files();
                if (token.expired() || !current || current.get() != fs_identity)
                    return;
                MessageDialog(m_parent, msg, _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
            });
            return;
        }
        auto &file = current_fs->GetFile(*current);

        Slic3r::DynamicPrintConfig config;
        Slic3r::Model              model;
        Slic3r::PlateDataPtrs      plate_data_list;
        ScopeGuard                 release_plates([&plate_data_list] { Slic3r::release_PlateData_list(plate_data_list); });
        Slic3r::Semver             file_version;
        std::istringstream is(data);
        if (!Slic3r::load_gcode_3mf_from_stream(is, &config, &model, &plate_data_list, &file_version)
                || plate_data_list.empty()) {
            MessageDialog(m_parent,
                _L("Failed to parse model information."),
                _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
            return;
        }
        if (token.expired() || m_host.files() != current_fs || !current_fs->ResolveFile(identity))
            return;

        StoredPrintPlates plates;
        plates.reserve(plate_data_list.size());
        for (Slic3r::PlateData*& plate : plate_data_list)
            if (plate)
                plates.emplace_back(std::exchange(plate, nullptr));
        release_plates.reset();

        std::string file_path = file.path;
        if (!file_path.empty() && file_path[0] == '/') {
            file_path.erase(0, 1);
        }

        int gcode_file_count = Slic3r::GUI::wxGetApp().plater()->update_print_required_data(
            config, model, std::move(plates), file.name, file_path);

        if (gcode_file_count > 0) {
            wxPostEvent(Slic3r::GUI::wxGetApp().plater(), SimpleEvent(EVT_PRINT_FROM_SDCARD_VIEW));
        }
        else {
            MessageDialog dlg(m_parent, _L("The .gcode.3mf file contains no G-code data. Please slice it with Orca Slicer and export a new .gcode.3mf file."),
                wxEmptyString, wxICON_WARNING | wxOK);
            auto res = dlg.ShowModal();
        }
    })) {
        if (m_progress_dialog == dlg) {
            m_progress_dialog = nullptr;
            dlg->Destroy();
        }
        m_legacy_pending = false;
        m_legacy_files.reset();
        return;
    }
}

std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj)
{
    // A firmware update blocks a stored-file print (OPCP 04 Firmware update state).
    if (obj->upgrade_force_upgrade)
        return PrintStatusNeedForceUpgrading;
    if (obj->is_in_upgrading())
        return PrintStatusInUpgrading;
    if (obj->is_in_printing() || obj->ams_status_main == AMS_STATUS_MAIN_FILAMENT_CHANGE)
        return PrintStatusInPrinting;
    if (obj->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD)
        return PrintStatusNoSdcard;
    return std::nullopt;
}

// A stored file of an OPCP printer is started as it is, from here rather than through the print dialog: the
// start carries no job options, so the printer prints by its own settings (OPCP 07, Job options). A sliced
// project starts one of the plates it holds G-code for, which the printer lists in the file's metadata;
// a plain G-code starts whole.
void StoredPrintWorkflow::printStoredFile(size_t index)
{
    auto                            fs      = m_host.files();
    const PrinterStorageCapabilities &caps   = m_host.capabilities();
    DeviceManager*                  devices = wxGetApp().getDeviceManager();
    MachineObject*                  obj     = devices ? devices->get_selected_machine() : nullptr;
    // A print still waiting for its timelapse storage check is the one being started.
    if (!fs || caps.stored_print != StoredPrintMode::StoredPath || !m_host.matches_device(obj) ||
        index >= fs->GetCount() || !fs->IsPrintable(fs->GetFile(index)) || m_print_check_timer.IsRunning())
        return;
    if (const auto refusal = stored_file_print_refusal(obj)) {
        MessageDialog(m_parent, PrePrintChecker::get_pre_state_msg(*refusal), _L("Print file"), wxOK | wxICON_WARNING).ShowModal();
        return;
    }

    const std::string path = fs->GetFile(index).path;
    const std::string name = fs->GetFile(index).name;
    if (!boost::iends_with(path, ".gcode.3mf")) {
        confirmStoredPrint(path, from_u8(name), 0, {});
        return;
    }
    // Reading the plates of a stored project needs the printer's file metadata.
    if (!caps.files.metadata)
        return;
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent) {
        MessageDialog(m_parent, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
        return;
    }
    if (m_print_plates_pending)
        return;
    m_print_plates_pending = true;
    const std::string      machine = m_host.machine_id();
    // Keep only plain-data lifetime handles in the agent callback: raw `this` is dereferenced
    // exclusively on the GUI thread and only after m_token confirms the workflow still lives. No
    // wxWeakRef or other wx object is copied or destroyed on the worker thread.
    const std::weak_ptr<int>     token       = std::weak_ptr<int>(m_token);
    const PrinterFileSystem     *fs_identity = fs.get();
    auto answer = [this, token, machine, path, name, fs_identity](int result, PrinterFileMetadata meta) {
        if (token.expired())
            return;
        m_print_plates_pending = false;
        DeviceManager* answer_devices = wxGetApp().getDeviceManager();
        MachineObject* answer_obj     = answer_devices ? answer_devices->get_selected_machine() : nullptr;
        auto           current_fs     = m_host.files();
        if (!answer_obj || answer_obj->get_dev_id() != machine || !current_fs || current_fs.get() != fs_identity ||
            m_host.machine_id() != machine || !m_host.matches_device(answer_obj) ||
            m_host.capabilities().stored_print != StoredPrintMode::StoredPath)
            return;
        if (result != BAMBU_NETWORK_SUCCESS) {
            MessageDialog(m_parent, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
            return;
        }
        if (meta.plates.empty()) {
            MessageDialog(m_parent, _L("This project holds no sliced plate to print."), _L("Print file"), wxOK | wxICON_WARNING).ShowModal();
            return;
        }
        confirmStoredPrint(path, from_u8(name), meta.plates.front(), meta.plates);
    };
    // The agent answers on the main thread, by when the workflow may have been cancelled or moved to another
    // printer. A request it cannot send it answers at once, or only by its result.
    const int sent = agent->get_printer_file_metadata(machine, path,
        [answer = std::move(answer)](int result, PrinterFileMetadata meta) mutable {
            if (wxIsMainThread()) {
                answer(result, std::move(meta));
                return;
            }
            if (wxTheApp == nullptr)
                return;
            wxGetApp().CallAfter([answer = std::move(answer), result, meta = std::move(meta)]() mutable {
                answer(result, std::move(meta));
            });
        });
    if (sent != BAMBU_NETWORK_SUCCESS && m_print_plates_pending) {
        m_print_plates_pending = false;
        if (!token.expired() && m_host.machine_id() == machine && m_host.files() == fs)
            MessageDialog(m_parent, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
    }
}

void StoredPrintWorkflow::confirmStoredPrint(const std::string& path, const wxString& name, int plate, const std::vector<int>& plates)
{
    const std::weak_ptr<int> token(m_token);
    const std::string        machine = m_host.machine_id();
    auto                     fs      = m_host.files();
    DeviceManager*           devices = wxGetApp().getDeviceManager();
    MachineObject*           obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!fs || !obj || obj->get_dev_id() != machine || !m_host.matches_device(obj) ||
        m_print_check_timer.IsRunning())
        return;
    if (plates.size() > 1) {
        PlatePickDialog dlg(m_parent, name, plates);
        if (dlg.ShowModal() != wxID_OK || token.expired())
            return;
        plate = dlg.plate();
    } else {
        MessageDialog dlg(m_parent, wxString::Format(_L("Do you want to print the file '%s' from printer?"), name), _L("Print file"),
                          wxYES_NO | wxICON_WARNING);
        if (dlg.ShowModal() != wxID_YES || token.expired())
            return;
    }
    // The dialogs may have outlived the session, its filesystem or this workflow: reacquire the
    // printer and check everything the request will use before going on.
    devices = wxGetApp().getDeviceManager();
    obj     = devices ? devices->get_selected_machine() : nullptr;
    if (token.expired() || !obj || obj->get_dev_id() != machine || !m_host.matches_device(obj) ||
        m_host.files() != fs || m_host.capabilities().stored_print != StoredPrintMode::StoredPath ||
        m_print_check_timer.IsRunning())
        return;
    // As from the print dialog, a print that records a timelapse first asks whether the timelapse storage
    // has room. A stored file's layer count is not known, which the check reads as 0 (OPCP 08, Timelapse
    // storage).
    if (obj->checks_timelapse_storage()) {
        m_print_check_machine            = machine;
        m_print_check_path               = path;
        m_print_check_plate              = plate;
        m_print_check_files              = fs;
        m_print_check_deleting           = false;
        m_print_check_elapsed_ms         = 0;
        obj->timelapse_storage_check_done   = false;
        obj->timelapse_storage_check_result = -1;
        obj->command_ipcam_check_timelapse_storage("", 0);
        m_print_check_timer.Start(kPrintCheckIntervalMs);
        return;
    }
    sendStoredPrint(token, fs, path, plate);
}

void StoredPrintWorkflow::sendStoredPrint(const std::weak_ptr<int>& token, const boost::shared_ptr<PrinterFileSystem>& fs,
                                          const std::string& path, int plate)
{
    if (token.expired() || !fs || m_host.files() != fs ||
        m_host.capabilities().stored_print != StoredPrintMode::StoredPath)
        return;
    const std::string machine = m_host.machine_id();
    DeviceManager*    devices = wxGetApp().getDeviceManager();
    MachineObject*    obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != machine || !m_host.matches_device(obj))
        return;
    PrintParams params;
    params.dev_id          = machine;
    params.dst_file        = path;
    params.plate_index     = plate;
    params.connection_type = obj->connection_type();
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent || agent->start_sdcard_print(params, {}, {}) != BAMBU_NETWORK_SUCCESS)
        MessageDialog(m_parent, _L("Failed to start the print job."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
}

// Waits for the reply to the timelapse storage check, then for the deletion the user chose, each at most
// kPrintCheckTimeoutMs: a check that fails or goes unanswered lets the print go ahead.
void StoredPrintWorkflow::onPrintCheckTimer(wxTimerEvent&)
{
    const std::weak_ptr<int> token(m_token);
    const std::string        machine = m_host.machine_id();
    DeviceManager*           devices = wxGetApp().getDeviceManager();
    MachineObject*           obj     = devices ? devices->get_selected_machine() : nullptr;
    if (token.expired() || !obj || !m_print_check_files || obj->get_dev_id() != m_print_check_machine ||
        m_print_check_machine != machine || m_host.files() != m_print_check_files ||
        m_host.capabilities().stored_print != StoredPrintMode::StoredPath) {
        m_print_check_timer.Stop();
        m_print_check_files.reset();
        return;
    }
    m_print_check_elapsed_ms += kPrintCheckIntervalMs;
    const bool done = m_print_check_deleting ? obj->timelapse_delete_done.load() : obj->timelapse_storage_check_done.load();
    if (!done && m_print_check_elapsed_ms < kPrintCheckTimeoutMs)
        return;
    m_print_check_timer.Stop();
    if (m_print_check_deleting || !obj->timelapse_storage_lacks_room()) {
        sendStoredPrint(token, m_print_check_files, m_print_check_path, m_print_check_plate);
        m_print_check_files.reset();
        return;
    }
    const int answer = ask_to_delete_oldest_timelapse_videos(m_parent);
    if (token.expired())
        return;
    // The question was modal: check the device, session and filesystem again before commanding it.
    devices = wxGetApp().getDeviceManager();
    obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_print_check_machine || !m_host.matches_device(obj) ||
        m_host.files() != m_print_check_files ||
        m_host.capabilities().stored_print != StoredPrintMode::StoredPath) {
        m_print_check_files.reset();
        return;
    }
    if (answer == wxID_YES) {
        obj->command_ipcam_delete_oldest_timelapse("", 0);
        m_print_check_deleting   = true;
        m_print_check_elapsed_ms = 0;
        m_print_check_timer.Start(kPrintCheckIntervalMs);
    } else if (answer == wxID_NO) {
        sendStoredPrint(token, m_print_check_files, m_print_check_path, m_print_check_plate);
        m_print_check_files.reset();
    } else {
        m_print_check_files.reset();
    }
}

} // namespace GUI
} // namespace Slic3r
