#include "StoredPrintWorkflow.hpp"

#include "PrinterFileSystem.h"
#include "PrinterStorageTypes.hpp"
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
#include "slic3r/GUI/PrePrintChecker.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/DialogButtons.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/ProgressDialog.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"

#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Semver.hpp>
#include "libslic3r/Utils.hpp"

#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/weak_ptr.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/progdlg.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/window.h>

namespace Slic3r {
namespace GUI {

namespace {

struct MediaProgressDialog : ProgressDialog
{
    MediaProgressDialog(wxString title, wxWindow* parent, std::function<void()> cancel)
        : ProgressDialog(title, "", 100, parent, wxPD_NO_PROGRESS | wxPD_APP_MODAL | wxPD_CAN_ABORT)
        , m_cancel(std::move(cancel)) {}
    void OnCancel() override { m_cancel(); }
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

StoredPrintWorkflowCore::StoredPrintWorkflowCore(StoredPrintWorkflowCoreHost host)
    : m_host(std::move(host))
{
}

StoredPrintWorkflowCore::~StoredPrintWorkflowCore()
{
    Cancel();
}

bool StoredPrintWorkflowCore::isCurrent(const std::weak_ptr<int>& token) const
{
    const std::shared_ptr<int> locked = token.lock();
    return locked && m_active && m_active->token == locked;
}

std::optional<StoredPrintTarget> StoredPrintWorkflowCore::validateTarget() const
{
    if (!m_active || !m_active->token || !m_host.target)
        return std::nullopt;
    const boost::shared_ptr<PrinterFileSystem>             files = m_active->files.lock();
    const std::shared_ptr<Slic3r::IPrinterFileOperations> operations = m_active->operations.lock();
    if (!files || !operations)
        return std::nullopt;
    std::optional<StoredPrintTarget> target = m_host.target();
    if (!target || !target->files || !target->operations)
        return std::nullopt;
    if (target->files.get() != files.get() || target->operations.get() != operations.get())
        return std::nullopt;
    if (target->dev_id != m_active->dev_id || target->connection_generation != m_active->connection_generation)
        return std::nullopt;
    if (!files->IsAttached() || files->GetDeviceId() != m_active->dev_id)
        return std::nullopt;
    return target;
}

std::optional<size_t> StoredPrintWorkflowCore::validateResolved() const
{
    const std::optional<StoredPrintTarget> target = validateTarget();
    if (!target)
        return std::nullopt;
    const boost::shared_ptr<PrinterFileSystem>& files = target->files;
    const std::optional<size_t> index = files->ResolveFile(m_active->file_identity);
    if (!index)
        return std::nullopt;
    const PrinterFileSystem::StoredPrintPlan plan = files->PrintPlan(files->GetFile(*index));
    if (plan.mode != m_active->expected_mode || plan.needs_plate_metadata != m_active->needs_plate_metadata)
        return std::nullopt;
    return index;
}

void StoredPrintWorkflowCore::startTimer()
{
    if (m_timer_running)
        return;
    m_timer_running = true;
    if (m_host.start_print_check_timer)
        m_host.start_print_check_timer();
}

void StoredPrintWorkflowCore::stopTimer()
{
    if (!m_timer_running)
        return;
    m_timer_running = false;
    if (m_host.stop_print_check_timer)
        m_host.stop_print_check_timer();
}

void StoredPrintWorkflowCore::closeArchiveProgress()
{
    if (!m_active || !m_active->archive_progress_open)
        return;
    m_active->archive_progress_open = false;
    if (m_host.end_archive_progress)
        m_host.end_archive_progress();
}

void StoredPrintWorkflowCore::abortActive()
{
    if (!m_active)
        return;
    // Invalidate every outstanding answer before tearing down what it may still reach.
    m_active->token.reset();
    const bool                               archive_pending = m_active->stage == ActiveRequest::Stage::ArchivePending;
    const bool                               progress_open   = m_active->archive_progress_open;
    const boost::weak_ptr<PrinterFileSystem> files           = m_active->files;
    m_active.reset();
    stopTimer();
    if (archive_pending) {
        if (const boost::shared_ptr<PrinterFileSystem> fs = files.lock())
            fs->FetchModelCancel();
    }
    if (progress_open && m_host.end_archive_progress)
        m_host.end_archive_progress();
}

void StoredPrintWorkflowCore::Cancel()
{
    abortActive();
    stopTimer();
}

void StoredPrintWorkflowCore::Start(size_t index)
{
    if (m_active || !m_host.target)
        return;
    std::optional<StoredPrintTarget> target = m_host.target();
    if (!target || !target->files || !target->operations || !target->files->IsAttached() ||
        target->files->GetDeviceId() != target->dev_id)
        return;
    boost::shared_ptr<PrinterFileSystem> fs = target->files;
    if (fs->GetFileType() != PrinterFileSystem::F_MODEL || index >= fs->GetCount())
        return;
    const PrinterFileSystem::File& file = fs->GetFile(index);
    const PrinterFileSystem::StoredPrintPlan plan = fs->PrintPlan(file);
    if (plan.mode == StoredPrintMode::NoPrint)
        return;
    const std::vector<PrinterFileSystem::FileIdentity> captured = fs->CaptureFiles(index);
    if (captured.size() != 1)
        return;

    auto active                          = std::make_unique<ActiveRequest>();
    active->token                        = std::make_shared<int>(0);
    active->files                        = fs;
    active->operations                   = target->operations;
    active->dev_id                       = target->dev_id;
    active->connection_generation        = target->connection_generation;
    active->file_identity                = captured.front();
    active->expected_mode                = plan.mode;
    active->needs_plate_metadata         = plan.needs_plate_metadata;
    m_active                             = std::move(active);

    if (plan.mode == StoredPrintMode::ModelArchive) {
        startArchive();
        return;
    }
    if (plan.mode == StoredPrintMode::StoredPath) {
        beginStoredPath();
        return;
    }
    abortActive();
}

void StoredPrintWorkflowCore::beginStoredPath()
{
    const std::optional<size_t> index = validateResolved();
    if (!index) {
        abortActive();
        return;
    }
    if (m_host.print_refusal) {
        if (const std::optional<PrintDialogStatus> refusal = m_host.print_refusal()) {
            const PrintDialogStatus status = *refusal;
            abortActive();
            if (m_host.notify_refusal)
                m_host.notify_refusal(status);
            return;
        }
    }
    const std::optional<size_t> current = validateResolved();
    if (!current) {
        abortActive();
        return;
    }
    const boost::shared_ptr<PrinterFileSystem> fs = m_active->files.lock();
    if (!fs) {
        abortActive();
        return;
    }
    const PrinterFileSystem::File& file = fs->GetFile(*current);
    if (m_active->needs_plate_metadata) {
        dispatchMetadata(file.path);
        return;
    }
    beginConfirm(file.name, 0, {});
}

void StoredPrintWorkflowCore::dispatchMetadata(const std::string& path)
{
    const std::optional<StoredPrintTarget> target = validateTarget();
    if (!target || !validateResolved()) {
        abortActive();
        return;
    }
    const std::shared_ptr<Slic3r::IPrinterFileOperations> operations = target->operations;
    const std::string                                     dev_id     = m_active->dev_id;
    const std::weak_ptr<int>                              token      = m_active->token;
    m_active->stage = ActiveRequest::Stage::MetadataPending;

    auto post = m_host.marshal;
    auto answer = [this, token, post](int result, PrinterFileMetadata meta) mutable {
        if (token.expired())
            return;
        auto deliver = [this, token, result, meta = std::move(meta)]() mutable {
            if (token.expired())
                return;
            onMetadataResult(token, result, std::move(meta));
        };
        if (post)
            post(std::move(deliver));
        else
            deliver();
    };
    const int sent = operations->get_printer_file_metadata(dev_id, path, std::move(answer));
    if (!isCurrent(token))
        return;
    if (m_active->stage != ActiveRequest::Stage::MetadataPending)
        return;
    if (sent != 0) {
        onMetadataResult(token, sent, {});
        return;
    }
    // A request that was invalidated while the provider dispatched it must not wait for an answer.
    if (!validateResolved())
        abortActive();
}

void StoredPrintWorkflowCore::onMetadataResult(const std::weak_ptr<int>& token, int result, PrinterFileMetadata meta)
{
    if (!isCurrent(token) || m_active->stage != ActiveRequest::Stage::MetadataPending)
        return;
    m_active->stage = ActiveRequest::Stage::Confirming;
    const std::optional<size_t> index = validateResolved();
    if (!index) {
        abortActive();
        return;
    }
    if (result != 0) {
        abortActive();
        if (m_host.notify_error)
            m_host.notify_error(StoredPrintError::MetadataFailed, {});
        return;
    }
    if (meta.plates.empty()) {
        abortActive();
        if (m_host.notify_error)
            m_host.notify_error(StoredPrintError::NoPlates, {});
        return;
    }
    const boost::shared_ptr<PrinterFileSystem> fs = m_active->files.lock();
    if (!fs) {
        abortActive();
        return;
    }
    const PrinterFileSystem::File& file = fs->GetFile(*index);
    beginConfirm(file.name, meta.plates.front(), meta.plates);
}

void StoredPrintWorkflowCore::beginConfirm(const std::string& name, int plate, const std::vector<int>& plates)
{
    if (!validateResolved()) {
        abortActive();
        return;
    }
    const std::weak_ptr<int> token = m_active->token;
    if (plates.size() > 1) {
        std::optional<int> chosen;
        if (m_host.choose_plate)
            chosen = m_host.choose_plate(name, plates);
        if (!isCurrent(token))
            return;
        if (!chosen) {
            abortActive();
            return;
        }
        plate = *chosen;
    } else {
        const bool confirmed = m_host.confirm_print ? m_host.confirm_print(name) : false;
        if (!isCurrent(token))
            return;
        if (!confirmed) {
            abortActive();
            return;
        }
    }
    if (!validateResolved()) {
        abortActive();
        return;
    }
    m_active->plate = plate;

    if (m_host.checks_timelapse_storage && m_host.checks_timelapse_storage()) {
        if (!validateResolved()) {
            abortActive();
            return;
        }
        m_active->stage      = ActiveRequest::Stage::TimelapseChecking;
        m_active->elapsed_ms = 0;
        if (m_host.start_timelapse_storage_check)
            m_host.start_timelapse_storage_check();
        if (!validateResolved()) {
            abortActive();
            return;
        }
        startTimer();
        return;
    }
    m_active->stage = ActiveRequest::Stage::StoredPath;
    sendStoredPrint();
}

void StoredPrintWorkflowCore::OnPrintCheckTimer()
{
    if (!m_active || !m_timer_running)
        return;
    if (!validateResolved()) {
        abortActive();
        return;
    }
    const std::weak_ptr<int> token = m_active->token;
    const bool               deleting = m_active->stage == ActiveRequest::Stage::TimelapseDeleting;
    if (!deleting && m_active->stage != ActiveRequest::Stage::TimelapseChecking) {
        abortActive();
        return;
    }
    m_active->elapsed_ms += kPrintCheckIntervalMs;
    const bool done = deleting ? (m_host.timelapse_delete_done && m_host.timelapse_delete_done())
                               : (m_host.timelapse_storage_check_done && m_host.timelapse_storage_check_done());
    if (!done && m_active->elapsed_ms < kPrintCheckTimeoutMs)
        return;
    stopTimer();
    if (!isCurrent(token))
        return;
    if (deleting) {
        m_active->stage = ActiveRequest::Stage::StoredPath;
        sendStoredPrint();
        return;
    }
    const bool lacks_room = done && m_host.timelapse_storage_lacks_room && m_host.timelapse_storage_lacks_room();
    if (!lacks_room) {
        m_active->stage = ActiveRequest::Stage::StoredPath;
        sendStoredPrint();
        return;
    }
    onPrintCheckExpired(token);
}

void StoredPrintWorkflowCore::onPrintCheckExpired(const std::weak_ptr<int>& token)
{
    if (!isCurrent(token))
        return;
    if (!validateResolved()) {
        abortActive();
        return;
    }
    const StoredPrintDeleteChoice answer = m_host.ask_delete_oldest ? m_host.ask_delete_oldest() : StoredPrintDeleteChoice::Cancel;
    if (!isCurrent(token))
        return;
    if (!validateResolved()) {
        abortActive();
        return;
    }
    if (answer == StoredPrintDeleteChoice::DeleteAndPrint) {
        m_active->stage      = ActiveRequest::Stage::TimelapseDeleting;
        m_active->elapsed_ms = 0;
        if (m_host.start_delete_oldest_timelapse)
            m_host.start_delete_oldest_timelapse();
        if (!validateResolved()) {
            abortActive();
            return;
        }
        startTimer();
        return;
    }
    if (answer == StoredPrintDeleteChoice::PrintWithoutDeleting) {
        m_active->stage = ActiveRequest::Stage::StoredPath;
        sendStoredPrint();
        return;
    }
    abortActive();
}

void StoredPrintWorkflowCore::sendStoredPrint()
{
    const std::optional<size_t> index = validateResolved();
    if (!index) {
        abortActive();
        return;
    }
    if (m_host.print_refusal) {
        if (const std::optional<PrintDialogStatus> refusal = m_host.print_refusal()) {
            const PrintDialogStatus status = *refusal;
            abortActive();
            if (m_host.notify_refusal)
                m_host.notify_refusal(status);
            return;
        }
    }
    const std::optional<size_t> current = validateResolved();
    if (!current) {
        abortActive();
        return;
    }
    const boost::shared_ptr<PrinterFileSystem> fs = m_active->files.lock();
    const std::optional<StoredPrintTarget> target = validateTarget();
    if (!fs || !target) {
        abortActive();
        return;
    }
    const std::string connection_type = m_host.connection_type ? m_host.connection_type() : std::string();
    const std::optional<size_t> ready = validateResolved();
    if (!ready) {
        abortActive();
        return;
    }
    PrinterStoredPrintRequest request;
    request.dev_id          = m_active->dev_id;
    request.path            = fs->GetFile(*ready).path;
    request.plate_index     = m_active->plate;
    request.connection_type = connection_type;
    const int result        = target->operations->start_stored_print(request);
    const bool still_valid  = validateResolved().has_value();
    abortActive();
    if (result != 0 && still_valid && m_host.notify_error)
        m_host.notify_error(StoredPrintError::StartFailed, {});
}

void StoredPrintWorkflowCore::startArchive()
{
    const std::optional<size_t> index = validateResolved();
    if (!index) {
        abortActive();
        return;
    }
    const boost::shared_ptr<PrinterFileSystem> fs = m_active->files.lock();
    if (!fs || !m_host.begin_archive_progress) {
        abortActive();
        return;
    }
    const std::weak_ptr<int> token = m_active->token;
    const boost::weak_ptr<PrinterFileSystem> weak_fs = fs;
    auto cancel_fetch = [weak_fs, token]() {
        if (token.expired())
            return;
        if (const boost::shared_ptr<PrinterFileSystem> locked = weak_fs.lock())
            locked->FetchModelCancel();
    };
    m_active->stage                 = ActiveRequest::Stage::ArchiveProgress;
    m_active->archive_progress_open = true;
    const bool keep_going           = m_host.begin_archive_progress(cancel_fetch);
    if (!isCurrent(token))
        return;
    if (!keep_going) {
        if (const boost::shared_ptr<PrinterFileSystem> locked = fs)
            locked->FetchModelCancel();
        closeArchiveProgress();
        abortActive();
        return;
    }
    const std::optional<size_t> resolved = validateResolved();
    if (!resolved) {
        closeArchiveProgress();
        abortActive();
        return;
    }
    m_active->stage = ActiveRequest::Stage::ArchivePending;
    const bool started = fs->FetchModel(*resolved, [this, token](int result, std::string const& data) {
        if (token.expired())
            return;
        onArchiveResult(token, result, data);
    });
    if (!started) {
        if (isCurrent(token) && m_active->stage == ActiveRequest::Stage::ArchivePending) {
            closeArchiveProgress();
            abortActive();
        }
        return;
    }
    if (!isCurrent(token))
        return;
    if (m_active->stage == ActiveRequest::Stage::ArchivePending && !validateResolved()) {
        closeArchiveProgress();
        abortActive();
    }
}

void StoredPrintWorkflowCore::onArchiveResult(const std::weak_ptr<int>& token, int result, const std::string& data)
{
    if (!isCurrent(token) || m_active->stage != ActiveRequest::Stage::ArchivePending)
        return;
    m_active->stage = ActiveRequest::Stage::ArchiveDelivering;
    closeArchiveProgress();
    if (!isCurrent(token))
        return;
    const std::optional<size_t> index = validateResolved();
    if (!index) {
        abortActive();
        return;
    }
    if (result == PrinterFileSystem::ERROR_CANCEL) {
        abortActive();
        return;
    }
    if (result != PrinterFileSystem::SUCCESS) {
        abortActive();
        if (m_host.notify_error)
            m_host.notify_error(StoredPrintError::ArchiveFailed, data);
        return;
    }
    const boost::shared_ptr<PrinterFileSystem> fs = m_active->files.lock();
    if (!fs) {
        abortActive();
        return;
    }
    const PrinterFileSystem::File& file = fs->GetFile(*index);
    std::string name = file.name;
    std::string path = file.path;
    if (!path.empty() && path[0] == '/')
        path.erase(0, 1);
    if (m_host.deliver_model_archive) {
        auto revalidate = [this, token]() -> bool {
            if (token.expired() || !isCurrent(token))
                return false;
            return validateResolved().has_value();
        };
        m_host.deliver_model_archive(data, std::move(name), std::move(path), std::move(revalidate));
    }
    if (isCurrent(token))
        abortActive();
}

std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj)
{
    if (!obj)
        return std::nullopt;
    // A firmware update blocks a stored-file print (OPCP 04 Firmware update state).
    if (obj->upgrade_force_upgrade)
        return PrintStatusNeedForceUpgrading;
    if (obj->is_in_upgrading())
        return PrintStatusInUpgrading;
    if (obj->is_in_printing() || obj->ams_status_main == AMS_STATUS_MAIN_FILAMENT_CHANGE)
        return PrintStatusInPrinting;
    if (obj->GetStorage() && obj->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD)
        return PrintStatusNoSdcard;
    return std::nullopt;
}

StoredPrintWorkflow::StoredPrintWorkflow(wxWindow* parent, StoredPrintWorkflowHost host)
    : m_parent(parent)
    , m_host(std::move(host))
    , m_print_check_timer(this)
{
    m_print_check_timer.SetOwner(this);
    m_core = std::make_unique<StoredPrintWorkflowCore>(makeCoreHost());
    Bind(wxEVT_TIMER, &StoredPrintWorkflow::onPrintCheckTimer, this, m_print_check_timer.GetId());
}

StoredPrintWorkflow::~StoredPrintWorkflow()
{
    Cancel();
    m_core.reset();
    Unbind(wxEVT_TIMER, &StoredPrintWorkflow::onPrintCheckTimer, this, m_print_check_timer.GetId());
    m_print_check_timer.Stop();
}

void StoredPrintWorkflow::Cancel()
{
    if (m_core)
        m_core->Cancel();
    if (m_progress_dialog) {
        m_progress_dialog->Destroy();
        m_progress_dialog = nullptr;
    }
}

void StoredPrintWorkflow::Start(size_t index)
{
    if (m_core)
        m_core->Start(index);
}

void StoredPrintWorkflow::onPrintCheckTimer(wxTimerEvent&)
{
    if (m_core)
        m_core->OnPrintCheckTimer();
}

StoredPrintWorkflowCoreHost StoredPrintWorkflow::makeCoreHost()
{
    StoredPrintWorkflowCoreHost host;
    host.target = [this]() -> std::optional<StoredPrintTarget> {
        return m_host.target ? m_host.target() : std::nullopt;
    };
    host.marshal = [](std::function<void()> fn) {
        if (wxIsMainThread()) {
            fn();
            return;
        }
        if (wxTheApp == nullptr)
            return;
        wxGetApp().CallAfter(std::move(fn));
    };
    host.print_refusal = [this]() -> std::optional<PrintDialogStatus> {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return stored_file_print_refusal(obj);
    };
    host.checks_timelapse_storage = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return obj && obj->checks_timelapse_storage();
    };
    host.start_timelapse_storage_check = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        if (!obj)
            return;
        obj->timelapse_storage_check_done   = false;
        obj->timelapse_storage_check_result = -1;
        obj->command_ipcam_check_timelapse_storage("", 0);
    };
    host.timelapse_storage_check_done = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return obj && obj->timelapse_storage_check_done.load();
    };
    host.timelapse_storage_lacks_room = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return obj && obj->timelapse_storage_lacks_room();
    };
    host.start_delete_oldest_timelapse = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        if (obj)
            obj->command_ipcam_delete_oldest_timelapse("", 0);
    };
    host.timelapse_delete_done = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return obj && obj->timelapse_delete_done.load();
    };
    host.connection_type = [this]() {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        return obj ? obj->connection_type() : std::string();
    };
    host.begin_archive_progress = [this](const std::function<void()>& cancel_fetch) {
        auto* dlg = new MediaProgressDialog(_L_CONTEXT("Print", "Verb"), m_parent, cancel_fetch);
        m_progress_dialog = dlg;
        const bool keep_going = dlg->Update(0, _L("Fetching model information..."));
        if (m_progress_dialog != dlg)
            return false;
        if (!keep_going || dlg->WasCanceled())
            return false;
        return true;
    };
    host.end_archive_progress = [this]() {
        if (m_progress_dialog) {
            m_progress_dialog->Destroy();
            m_progress_dialog = nullptr;
        }
    };
    host.deliver_model_archive = [this](std::string data, std::string name, std::string path,
                                        std::function<bool()> revalidate) {
        Slic3r::DynamicPrintConfig config;
        Slic3r::Model              model;
        Slic3r::PlateDataPtrs      plate_data_list;
        ScopeGuard                 release_plates([&plate_data_list] { Slic3r::release_PlateData_list(plate_data_list); });
        Slic3r::Semver             file_version;
        std::istringstream         is(data);
        if (!Slic3r::load_gcode_3mf_from_stream(is, &config, &model, &plate_data_list, &file_version) ||
            plate_data_list.empty()) {
            if (!revalidate || revalidate())
                MessageDialog(m_parent, _L("Failed to parse model information."), _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
            return;
        }
        if (revalidate && !revalidate())
            return;
        StoredPrintPlates plates;
        plates.reserve(plate_data_list.size());
        for (Slic3r::PlateData*& plate : plate_data_list)
            if (plate)
                plates.emplace_back(std::exchange(plate, nullptr));
        release_plates.reset();
        const int gcode_file_count = Slic3r::GUI::wxGetApp().plater()->update_print_required_data(
            config, model, std::move(plates), name, path);
        if (gcode_file_count > 0) {
            wxPostEvent(Slic3r::GUI::wxGetApp().plater(), SimpleEvent(EVT_PRINT_FROM_SDCARD_VIEW));
        } else {
            MessageDialog dlg(m_parent,
                              _L("The .gcode.3mf file contains no G-code data. Please slice it with Orca Slicer and export a new .gcode.3mf file."),
                              wxEmptyString, wxICON_WARNING | wxOK);
            dlg.ShowModal();
        }
    };
    host.choose_plate = [this](const std::string& name, const std::vector<int>& plates) -> std::optional<int> {
        PlatePickDialog dlg(m_parent, from_u8(name), plates);
        if (dlg.ShowModal() != wxID_OK)
            return std::nullopt;
        return dlg.plate();
    };
    host.confirm_print = [this](const std::string& name) {
        MessageDialog dlg(m_parent, wxString::Format(_L("Do you want to print the file '%s' from printer?"), from_u8(name)),
                          _L("Print file"), wxYES_NO | wxICON_WARNING);
        return dlg.ShowModal() == wxID_YES;
    };
    host.ask_delete_oldest = [this]() -> StoredPrintDeleteChoice {
        const int answer = ask_to_delete_oldest_timelapse_videos(m_parent);
        if (answer == wxID_YES)
            return StoredPrintDeleteChoice::DeleteAndPrint;
        if (answer == wxID_NO)
            return StoredPrintDeleteChoice::PrintWithoutDeleting;
        return StoredPrintDeleteChoice::Cancel;
    };
    host.start_print_check_timer = [this]() { m_print_check_timer.Start(StoredPrintWorkflowCore::kPrintCheckIntervalMs); };
    host.stop_print_check_timer  = [this]() { m_print_check_timer.Stop(); };
    host.notify_error = [this](StoredPrintError kind, const std::string& detail) {
        switch (kind) {
        case StoredPrintError::MetadataFailed:
            MessageDialog(m_parent, _L("Failed to fetch model information from printer."), _L("Print file"),
                          wxOK | wxICON_ERROR)
                .ShowModal();
            break;
        case StoredPrintError::ArchiveFailed: {
            const wxString message = detail.empty() ? _L("Failed to fetch model information from printer.") : from_u8(detail);
            MessageDialog(m_parent, message, _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
            break;
        }
        case StoredPrintError::NoPlates:
            MessageDialog(m_parent, _L("This project holds no sliced plate to print."), _L("Print file"),
                          wxOK | wxICON_WARNING)
                .ShowModal();
            break;
        case StoredPrintError::StartFailed:
            MessageDialog(m_parent, _L("Failed to start the print job."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
            break;
        }
    };
    host.notify_refusal = [this](PrintDialogStatus status) {
        MessageDialog(m_parent, PrePrintChecker::get_pre_state_msg(status), _L("Print file"), wxOK | wxICON_WARNING).ShowModal();
    };
    return host;
}

} // namespace GUI
} // namespace Slic3r
