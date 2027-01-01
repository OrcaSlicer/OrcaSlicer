#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <boost/smart_ptr/shared_ptr.hpp>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/timer.h>

#include "PrinterStorageTypes.hpp"
#include "slic3r/GUI/PrePrintChecker.hpp"

class PrinterFileSystem;
class wxWindow;

namespace Slic3r {

class MachineObject;

namespace GUI {

// The filesystem, composed storage capabilities and device identity the print workflow acts on,
// supplied by the panel that owns them.
struct StoredPrintWorkflowHost
{
    std::function<boost::shared_ptr<PrinterFileSystem>()> files;
    std::function<const PrinterStorageCapabilities&()>    capabilities;
    std::function<std::string()>                          machine_id;
    std::function<bool(MachineObject*)>                   matches_device;
};

// Why an OPCP printer cannot print a file from its storage now, in the print dialog's terms, or
// nothing when it can. It refuses as the print dialog does: while a job is loaded or a filament
// change runs, and while the printer reports no usable storage (OPCP 07, Storage state and
// Starting a print).
std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj);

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
    void printStoredFile(size_t index);
    void fetchModelArchive(size_t index);
    // Asks the user to print the stored file `path`, shown as `name`: a project with several `plates` asks
    // which, one plate or a plain G-code (`plate` 0) asks to go ahead. Then checks the timelapse storage
    // and starts it.
    void confirmStoredPrint(const std::string& path, const wxString& name, int plate, const std::vector<int>& plates);
    // Starts the stored file `path` on the panel's printer: the plate `plate` of a project, or a G-code.
    // `token` and `fs` identify the workflow and filesystem the start was prepared for.
    void sendStoredPrint(const std::weak_ptr<int>& token, const boost::shared_ptr<PrinterFileSystem>& fs,
                         const std::string& path, int plate);
    void onPrintCheckTimer(wxTimerEvent& event);

    wxWindow*             m_parent = nullptr;
    StoredPrintWorkflowHost m_host;
    // Ends with the workflow, so a stored-print answer arriving later finds it gone.
    std::shared_ptr<int>  m_token = std::make_shared<int>(0);
    // The progress dialog of a legacy model fetch still running, closed when the workflow is cancelled.
    wxWindow* m_progress_dialog = nullptr;
    // Whether a legacy model fetch has been dispatched and is waiting for its answer.
    bool      m_legacy_pending  = false;
    boost::shared_ptr<PrinterFileSystem> m_legacy_files;

    // A print from storage waiting for the timelapse storage check, or for the deletion of the oldest videos,
    // as the print dialog waits for them.
    static constexpr int kPrintCheckIntervalMs = 100;
    static constexpr int kPrintCheckTimeoutMs  = 5000;
    wxTimer                         m_print_check_timer;
    std::string                     m_print_check_machine;
    std::string                     m_print_check_path;
    boost::shared_ptr<PrinterFileSystem> m_print_check_files;
    int         m_print_check_plate      = 0;
    // Whether the plates of a project the user asked to print are still being read from the printer.
    bool        m_print_plates_pending   = false;
    bool        m_print_check_deleting   = false;
    int         m_print_check_elapsed_ms = 0;
};

} // namespace GUI
} // namespace Slic3r
