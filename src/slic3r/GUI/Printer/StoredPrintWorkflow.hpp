#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/weak_ptr.hpp>
#include <wx/event.h>
#include <wx/timer.h>

#include "PrinterFileSystem.h"
#include "PrinterStorageTypes.hpp"
#include "slic3r/GUI/PrePrintChecker.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"

class wxWindow;

namespace Slic3r {

class MachineObject;

namespace GUI {

// The validated device storage target a print workflow acts on. The panel supplies it only while
// the selected machine, effective agent identity and instance, connection generation and attached
// filesystem all still match what the panel attached.
struct StoredPrintTarget
{
    boost::shared_ptr<PrinterFileSystem>            files;
    std::shared_ptr<Slic3r::IPrinterFileOperations> operations;
    std::string                                     dev_id;
    std::uint64_t                                   connection_generation = 0;
};

enum class StoredPrintError
{
    MetadataFailed,
    ArchiveFailed,
    NoPlates,
    StartFailed,
};

enum class StoredPrintDeleteChoice
{
    DeleteAndPrint,
    PrintWithoutDeleting,
    Cancel,
};

// Device state and UI interactions the print workflow drives. Every device callback is invoked
// only after the request's target and file were validated on the GUI thread.
struct StoredPrintWorkflowCoreHost
{
    std::function<std::optional<StoredPrintTarget>()> target;

    // Delivers a provider callback on the UI thread; the callback must not capture wx objects.
    std::function<void(std::function<void()>)> marshal;

    std::function<std::optional<PrintDialogStatus>()> print_refusal;
    std::function<bool()>                             checks_timelapse_storage;
    std::function<void()>                             start_timelapse_storage_check;
    std::function<bool()>                             timelapse_storage_check_done;
    std::function<bool()>                             timelapse_storage_lacks_room;
    std::function<void()>                             start_delete_oldest_timelapse;
    std::function<bool()>                             timelapse_delete_done;
    std::function<std::string()>                      connection_type;

    // The archive fetch progress dialog; false when the user cancelled it.
    std::function<bool(const std::function<void()>& cancel_fetch)> begin_archive_progress;
    std::function<void()>                                          end_archive_progress;
    // Parses the archive and opens it in the Prepare flow, calling revalidate() immediately before
    // touching the plater.
    std::function<void(std::string data, std::string name, std::string path,
                       std::function<bool()> revalidate)>
        deliver_model_archive;

    std::function<std::optional<int>(const std::string& name, const std::vector<int>& plates)> choose_plate;
    std::function<bool(const std::string& name)>                                             confirm_print;
    std::function<StoredPrintDeleteChoice()>                                                 ask_delete_oldest;

    std::function<void()> start_print_check_timer;
    std::function<void()> stop_print_check_timer;

    std::function<void(StoredPrintError, const std::string& detail)> notify_error;
    std::function<void(PrintDialogStatus)>                           notify_refusal;
};

// Why an OPCP printer cannot print a file from its storage now, in the print dialog's terms, or
// nothing when it can. It refuses as the print dialog does: while a job is loaded or a filament
// change runs, and while the printer reports no usable storage (OPCP 07, Storage state and
// Starting a print).
std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj);

// The print workflow's validated request state and stages, independent of wx widgets so the
// ordering, cancellation and timelapse rules can be exercised with controlled callbacks.
class StoredPrintWorkflowCore
{
public:
    static constexpr int kPrintCheckIntervalMs = 100;
    static constexpr int kPrintCheckTimeoutMs  = 5000;

    explicit StoredPrintWorkflowCore(StoredPrintWorkflowCoreHost host);
    ~StoredPrintWorkflowCore();

    StoredPrintWorkflowCore(const StoredPrintWorkflowCore&)            = delete;
    StoredPrintWorkflowCore& operator=(const StoredPrintWorkflowCore&) = delete;

    void Start(size_t index);
    // Stops the timelapse check timer and makes answers to earlier requests find the workflow moved on.
    void Cancel();
    void OnPrintCheckTimer();

    bool IsActive() const { return m_active != nullptr; }
    bool IsPrintCheckTimerRunning() const { return m_timer_running; }

private:
    struct ActiveRequest
    {
        enum class Stage
        {
            StoredPath,
            MetadataPending,
            Confirming,
            TimelapseChecking,
            TimelapseDeleting,
            ArchiveProgress,
            ArchivePending,
            ArchiveDelivering,
        };

        std::shared_ptr<int>                             token;
        boost::weak_ptr<PrinterFileSystem>               files;
        std::weak_ptr<Slic3r::IPrinterFileOperations>    operations;
        std::string                                      dev_id;
        std::uint64_t                                    connection_generation = 0;
        PrinterFileSystem::FileIdentity                  file_identity;
        StoredPrintMode                                  expected_mode         = StoredPrintMode::NoPrint;
        bool                                             needs_plate_metadata  = false;
        int                                              plate                 = 0;
        int                                              elapsed_ms            = 0;
        Stage                                            stage                 = Stage::StoredPath;
        bool                                             archive_progress_open = false;
    };

    bool isCurrent(const std::weak_ptr<int>& token) const;
    std::optional<StoredPrintTarget> validateTarget() const;
    std::optional<size_t>            validateResolved() const;
    void                             abortActive();
    void                             closeArchiveProgress();
    void                             startTimer();
    void                             stopTimer();

    void beginStoredPath();
    void dispatchMetadata(const std::string& path);
    void onMetadataResult(const std::weak_ptr<int>& token, int result, PrinterFileMetadata meta);
    void beginConfirm(const std::string& name, int plate, const std::vector<int>& plates);
    void onPrintCheckExpired(const std::weak_ptr<int>& token);
    void sendStoredPrint();
    void startArchive();
    void onArchiveResult(const std::weak_ptr<int>& token, int result, const std::string& data);

    StoredPrintWorkflowCoreHost m_host;
    std::unique_ptr<ActiveRequest> m_active;
    bool                           m_timer_running = false;
};

// The filesystem target supplier the Storage panel hands to its print workflow.
struct StoredPrintWorkflowHost
{
    std::function<std::optional<StoredPrintTarget>()> target;
};

// Starts the print action of the Storage tab's model view: the stored file itself on a printer
// whose agent starts stored files, or the model archive read through the legacy file protocol.
class StoredPrintWorkflow : public wxEvtHandler
{
public:
    StoredPrintWorkflow(wxWindow* parent, StoredPrintWorkflowHost host);
    ~StoredPrintWorkflow() override;

    StoredPrintWorkflow(const StoredPrintWorkflow&)            = delete;
    StoredPrintWorkflow& operator=(const StoredPrintWorkflow&) = delete;

    void Start(size_t index);
    // Stops the timelapse check timer and makes answers to earlier requests find the workflow moved on.
    void Cancel();

private:
    void onPrintCheckTimer(wxTimerEvent& event);
    StoredPrintWorkflowCoreHost makeCoreHost();

    wxWindow*               m_parent = nullptr;
    StoredPrintWorkflowHost m_host;
    wxWindow*               m_progress_dialog = nullptr;
    wxTimer                 m_print_check_timer;
    std::unique_ptr<StoredPrintWorkflowCore> m_core;
};

} // namespace GUI
} // namespace Slic3r
