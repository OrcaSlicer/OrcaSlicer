#ifndef slic3r_GUI_PrinterFileSystem_h_
#define slic3r_GUI_PrinterFileSystem_h_

#include <boost/cstdint.hpp>
#include <boost/enable_shared_from_this.hpp>
#include <string>
#include <cstddef>
#include <cstdint>
#include <wx/types.h>
#include <ctime>
#include <memory>
#include <map>
#include <vector>
#include <utility>

#include <wx/bitmap.h>
#include <wx/event.h>
#include <wx/timer.h>

#include "PrinterStorageTypes.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"

#include <functional>
#include <optional>

wxDECLARE_EVENT(EVT_STATUS_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_MODE_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_FILE_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_SELECT_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_THUMBNAIL, wxCommandEvent);
wxDECLARE_EVENT(EVT_DOWNLOAD, wxCommandEvent);

namespace Slic3r {
namespace GUI { class BoostThreadWorker; }
}

class PrinterFileSystem : public wxEvtHandler, public boost::enable_shared_from_this<PrinterFileSystem>
{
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
        PRINTER_UPDATE_REQUIRED  = 26,
        ERROR_LIST               = 27,
    };

    // Generic device state a caller supplies for capability composition and mutation refusal
    // handling. The filesystem does not look up a device implementation or choose a transport.
    struct DeviceContext
    {
        bool ready = false;
        // Whether the printer offers one command ("files.mkdir", "info.get_print_history", ...).
        std::function<bool(const std::string &command)> offers_command;
        // Records an unsupported command on the device; true when its control should be hidden.
        std::function<bool(const std::string &command, int result, const std::string &reason)> note_unsupported;
        // Tells the user a storage command was refused.
        std::function<void(const std::string &command, const std::string &reason)> notify_refused;
    };
    using DeviceContextFn = std::function<DeviceContext()>;

public:
    PrinterFileSystem();

    ~PrinterFileSystem();

public:
    enum FileType {
        F_TIMELAPSE,
        F_VIDEO,
        F_MODEL,
        F_INVALID_TYPE,
    };

    enum GroupMode {
        G_NONE,
        G_MONTH,
        G_YEAR,
    };

    struct FileSystemOptions
    {
        bool directories = false;              // directory path in model listings/navigation
        bool restrict_printable_names = false; // IsOpcpPrintableName() check for stored-print selection
        // Placeholder picture resource for files without one; empty uses the neutral placeholder.
        std::string placeholder_asset;
    };

    void SetOptions(const FileSystemOptions &options);

    // The storage operations the attached provider offers for the current printer, kept in step
    // with FileSystemOptions by the composed capabilities.
    const Slic3r::PrinterFileCapabilities &GetCapabilities() const { return m_storage_capabilities.files; }
    const Slic3r::GUI::PrinterStorageCapabilities &GetStorageCapabilities() const { return m_storage_capabilities; }
    const Slic3r::PrinterStorageActions &GetStorageActions() const { return m_storage_actions; }
    // The provider's opaque storage token, passed back to it when it names another storage than the
    // default one. Empty when the provider uses its default storage.
    const std::string &GetInternalStorageSelector() const { return m_storage_actions.internal_storage_selector; }

    void SetFileType(FileType type, std::string const & storage = {});

    void SetGroupMode(GroupMode mode);

    size_t EnterSubGroup(size_t index);

    FileType GetFileType() const { return m_file_type; }

    GroupMode GetGroupMode() const { return m_group_mode; }

    template<typename T> using Callback = std::function<void(int, T)>;

    enum Flags {
        FF_SELECT         = 1,
        FF_THUMNAIL       = 2,      // Thumbnail ready
        FF_DOWNLOAD       = 4,      // Request download
        FF_DELETED        = 8,      // Request delete
        FF_FETCH_MODEL    = 16,     // Request model
    };

    struct Progress
    {
        wxInt64 size  = 0;
        wxInt64 total = 0;
        int     progress = 0;
    };

    struct Download;

    struct File
    {
        std::string name;
        std::string path;
        time_t time = 0;
        boost::uint64_t size = 0;
        int         flags = 0;
        wxBitmap    thumbnail;
        std::shared_ptr<Download> download;
        std::string local_path;
        std::map<std::string, std::string> metadata;
        // A directory in a model listing, which opens instead of printing or downloading.
        bool        is_dir = false;
        // Whether the file is addressed by its path or by a bare legacy name (old timelapse firmware).
        Slic3r::PrinterFileIdentifierKind identifier_kind = Slic3r::PrinterFileIdentifierKind::Path;

        bool IsSelect() const { return flags & FF_SELECT; }
        bool IsDownload() const { return flags & FF_DOWNLOAD; }
        int DownloadProgress() const;
        std::string Title() const;
        std::string Metadata(std::string const &key, std::string const &dflt) const;

        // Directories first, then the most recent files.
        friend bool operator<(File const & l, File const & r) { return l.is_dir != r.is_dir ? l.is_dir : l.time > r.time; }
    };

    // What a file was when the view captured it, so a mutation after a dialog can be applied only to
    // the same files. GUI-thread only.
    struct FileIdentity
    {
        std::uint64_t attach_generation = 0;
        FileType      type = F_INVALID_TYPE;
        std::string   storage;
        std::string   directory;
        Slic3r::PrinterFileIdentifier identifier;
        std::uint64_t size = 0;
        std::time_t   modified = 0;
        bool          is_dir = false;
    };

    struct Void {};

    typedef std::vector<File> FileList;

    void ListAllFiles();

    void DeleteFiles(size_t index);

    // Captures one file of the current view (a group card captures its underlying file), or every
    // selected underlying file for size_t(-1).
    std::vector<FileIdentity> CaptureFiles(size_t index) const;
    // The current index of the file captured by `identity`, when the same filesystem, view and file
    // are still shown.
    std::optional<size_t> ResolveFile(FileIdentity const &identity) const;
    // Deletes `files` only when the whole set still matches the current view; false aborts without
    // dispatching.
    bool DeleteFiles(std::vector<FileIdentity> const &files);

    void DownloadFiles(size_t index, std::string const &path);

    void DownloadCheckFiles(std::string const &path);

    void DownloadCheckFile(size_t index, std::function<void(std::optional<std::string>)> done);

    void DownloadCancel(size_t index);

    // Returns false when the file cannot be fetched now (invalid index, or another fetch running).
    bool FetchModel(size_t index, std::function<void(int, std::string const &)> callback);

    void FetchModelCancel();

    size_t GetCount() const;

    size_t GetIndexAtTime(boost::uint32_t time);

    void ToggleSelect(size_t index);

    void SelectAll(bool select);

    size_t GetSelectCount() const;

    void SetFocusRange(size_t start, size_t count);

    File const &GetFile(size_t index) const;

    File const &GetFile(size_t index, bool &select);

    // How the Storage tab prints `file`. A directory or a provider without a stored-print action is
    // never printable. With restrict_printable_names only G-code, plain or in a sliced .gcode.3mf,
    // is offered; otherwise every listed model file is. Stored-path projects need plate metadata.
    struct StoredPrintPlan
    {
        Slic3r::StoredPrintMode mode = Slic3r::StoredPrintMode::NoPrint;
        bool                    needs_plate_metadata = false;
    };
    bool IsPrintable(File const &file) const { return !file.is_dir && (!m_options.restrict_printable_names || IsOpcpPrintableName(file.name)); }
    StoredPrintPlan PrintPlan(File const &file) const;
    static bool IsOpcpPrintableName(std::string const &name);

    // Whether the printer left files out of the latest list.
    bool IsListTruncated() const { return m_list_truncated; }

    // The directory of the model listing that is shown, relative to the root: "" for the root itself.
    // Entering another lists it at once.
    std::string const &GetDirectory() const { return m_directory; }
    void EnterDirectory(std::string const &path);
    // The directory that holds `path`, "" for one at the top of the root.
    static std::string ParentDirectory(std::string const &path);
    // `name` inside the directory `directory`.
    static std::string JoinPath(std::string const &directory, std::string const &name);

    enum Status {
        Initializing,
        Connecting,
        ListSyncing,
        ListReady,
        Failed,
        Reconnecting,
    };

    Status GetStatus() const { return m_status; }
    int GetLastError() const { return m_last_error; }

    // Attaches the device implementation the filesystem calls directly. The context supplies the
    // device's ready state and command offers for capability composition; it is queried on the GUI
    // thread and must remain valid while the filesystem is attached.
    void Attach(std::string dev_id, std::shared_ptr<Slic3r::IPrinterFileOperations> operations,
                DeviceContextFn context = {});
    // Stops the filesystem and forgets the device implementation, resetting its connection state.
    void Detach();
    bool IsAttached() const { return !m_dev_id.empty(); }
    std::string const &GetDeviceId() const { return m_dev_id; }

    // Recomputes composed capabilities and retries a disabled or waiting connection when ready.
    void UpdateDeviceState();

    void Start();

    void Retry();

    void Stop(bool quit = false);

    bool waiting_enable() const { return m_waiting_enable; }
    bool waiting_support() const { return m_waiting_support; }
    std::string const &connection_status() const { return m_connection_status; }

    // Storage mutations: the answer is marshalled to the GUI thread, the list refreshed on success,
    // and an unsupported command recorded on the printer with the UI told to update its controls.
    void MakeDirectory(std::string const &path);
    void RemoveDirectory(std::string const &path);
    void MoveFile(std::string const &path, std::string const &to);

private:
    struct DownloadActivity;
    struct FetchModelActivity;
    struct DeleteActivity;
    struct FocusRunner;
    struct CheckRequest;
    struct KnownFile
    {
        Slic3r::PrinterFileRoot root = Slic3r::PrinterFileRoot::GCodes;
        boost::uint64_t        size = 0;
        Slic3r::PrinterFileIdentifierKind identifier_kind = Slic3r::PrinterFileIdentifierKind::Path;
    };

    void BuildGroups();

    void UpdateGroupSelect();

    void DeleteFilesContinue();
    void DispatchDeleteGroup(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index);
    void ApplyDeleteGroupOutcome(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index,
                                 Slic3r::PrinterFileDeleteOutcome const &outcome);
    void ApplyDeleteSingleResult(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index, int result);
    void FinishDeleteGroup(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index,
                           std::vector<bool> const &success);
    void AbandonDeleteActivity(std::shared_ptr<DeleteActivity> const &activity);
    void InvalidateDeleteActivity();
    bool HasFileIdentity(FileIdentity const &identity) const;
    bool RemoveFileIdentity(FileIdentity const &identity);
    void ClearFileIdentityPending(FileIdentity const &identity);
    void ClearAllDeletePending();

    void DownloadNextFile();

    void UpdateFocusThumbnail();
    void CancelFocusPreview();

    static void ParseMetadata(File &file, Slic3r::PrinterFileMetadata const &meta);

    void FileRemoved(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path);

    std::pair<FileList &, size_t> FindFile(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path);

    void SendChangedEvent(wxEventType type, size_t index = (size_t)-1, std::string const &str = {}, long extra = 0);

    DeviceContext CurrentDeviceContext() const;
    void          ComposeCapabilities(DeviceContext const &context);
    void          RefreshCapabilities();
    void          ApplyOptionsFromCapabilities();

    void RetryInternal(bool explicit_retry);
    void PrepareConnection();
    void ConnectReady();
    void ApplyPrepareInfo(std::uint64_t generation, std::uint64_t serial, bool waiting_enable, bool waiting_support, std::string const &status);
    void ApplyPrepareFailure(std::uint64_t generation, std::uint64_t serial, std::string const &status);
    void Transition(Status status, long extra = 0, std::string const &str = {});

    void ApplyListing(FileType type, std::string const &storage, std::string const &directory, bool directories,
                      std::string const &placeholder_asset, std::uint64_t generation, int result,
                      std::vector<Slic3r::PrinterFileEntry> entries, bool truncated);
    void SchedulePendingListing();

    KnownFile LookupKnown(std::string const &path, std::string const &name,
                          Slic3r::PrinterFileIdentifierKind identifier_kind = Slic3r::PrinterFileIdentifierKind::Path) const;

    void ChangeStorage(std::string const &command,
                       std::function<int(Slic3r::IPrinterFileOperations &, Slic3r::PrinterFileChangeFn)> send);
    void DeliverStorageChange(std::uint64_t generation, std::string const &command, Slic3r::PrinterFileChange const &change);

    static int listing_error(int result) noexcept;
    FileIdentity MakeFileIdentity(File const &file) const;
    void StartCheck(FileIdentity identity, std::string local_path,
                    std::function<void(std::optional<std::string>)> done);
    void ApplyCheckResult(std::shared_ptr<CheckRequest> const &request, bool valid);
    void InvalidateFileIdentityIndex() const { m_file_identity_index_valid = false; }
    void CancelPendingCheck(std::string const &path_key);
    void CancelPendingChecks();
    void BumpDownloadState(std::string const &path_key);
    void OnCheckTimer(wxTimerEvent &event);

    void CompleteDownload(std::shared_ptr<DownloadActivity> const &activity, int result, std::string const &local_path,
                          std::string const &error);
    void CompleteFetchModel(std::shared_ptr<FetchModelActivity> const &activity, int result, std::string const &data);
    void ApplyFetchArchiveResult(std::shared_ptr<FetchModelActivity> const &activity,
                                 Slic3r::PrinterModelArchiveRequest const &request,
                                 int result, std::string const &archive);
    void StartFetchArchiveFallback(std::shared_ptr<FetchModelActivity> const &activity,
                                   Slic3r::PrinterModelArchiveRequest const &request);

    template <typename T>
    void PostCallback(Callback<T> const& callback, int result, T const& resp)
    {
        PostCallback([=] { callback(result, resp); });
    }

    void PostCallback(std::function<void(void)> const & callback);

protected:
    FileType m_file_type = F_INVALID_TYPE;
    std::string m_file_storage;
    GroupMode m_group_mode = G_NONE;
    FileList m_file_list;
    std::map<std::pair<FileType, std::string>, FileList> m_file_list_cache;
    std::vector<size_t> m_group_year;
    std::vector<size_t> m_group_month;
    std::vector<int> m_group_flags;

private:
    size_t m_select_count = 0;
    size_t m_lock_start = 0;
    size_t m_lock_end   = 0;
    int m_task_flags = 0;

private:
    std::string m_dev_id;
    std::shared_ptr<Slic3r::IPrinterFileOperations> m_operations;
    DeviceContextFn m_context;
    std::uint64_t m_attach_generation = 0;
    std::uint64_t m_prepare_serial    = 0;
    bool m_prepare_enabled       = false;
    bool m_prepare_in_flight     = false;
    bool m_device_ready          = false;
    bool m_connection_ready      = false;
    bool m_waiting_enable        = false;
    bool m_waiting_support       = false;
    bool m_prepare_failure_retry_pending = false;
    bool m_prepare_auto_retry_used = false;
    std::string m_connection_status;
    bool m_quit = false;
    bool m_stopped = true;
    Status m_status = Reconnecting;
    int m_last_error = 0;
    FileSystemOptions m_options;
    bool m_options_explicit = false;
    Slic3r::PrinterStorageActions m_storage_actions;
    Slic3r::GUI::PrinterStorageCapabilities m_storage_capabilities;
    std::map<std::string, KnownFile> m_known_files;
    std::map<std::string, std::string> m_downloaded_checksums;
    mutable std::map<std::pair<Slic3r::PrinterFileIdentifierKind, std::string>, size_t> m_file_identity_index;
    mutable bool m_file_identity_index_valid = false;
    std::uint64_t m_list_generation = 0;
    bool m_list_truncated = false;
    bool m_retry_listing = false;
    std::string m_directory;

    std::map<std::string, std::shared_ptr<CheckRequest>> m_check_requests;
    std::map<std::string, std::uint64_t> m_download_state_versions;
    std::unique_ptr<Slic3r::GUI::BoostThreadWorker> m_check_worker;
    wxTimer m_check_timer;
    std::shared_ptr<DownloadActivity> m_download_activity;
    std::shared_ptr<FetchModelActivity> m_fetch_activity;
    std::shared_ptr<DeleteActivity> m_delete_activity;
    std::shared_ptr<FocusRunner> m_focus_activity;
};

#endif // !slic3r_GUI_PrinterFileSystem_h_
