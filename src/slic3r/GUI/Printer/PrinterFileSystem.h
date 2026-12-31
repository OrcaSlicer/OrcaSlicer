#ifndef slic3r_GUI_PrinterFileSystem_h_
#define slic3r_GUI_PrinterFileSystem_h_

#include <boost/cstdint.hpp>
#include <boost/smart_ptr/enable_shared_from_this.hpp>
#include <string>
#include <cstddef>
#include <wx/types.h>
#include <ctime>
#include <memory>
#include <map>
#include <vector>
#include <istream>
#include <utility>
#include <boost/thread/lock_types.hpp>
#include <atomic>

#include <wx/bitmap.h>
#include <wx/event.h>

#include <boost/thread.hpp>
#include <boost/enable_shared_from_this.hpp>

#include "IPrinterFileBackend.hpp"

#include <functional>
#include <deque>
#include <optional>

wxDECLARE_EVENT(EVT_STATUS_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_MODE_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_FILE_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_SELECT_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_THUMBNAIL, wxCommandEvent);
wxDECLARE_EVENT(EVT_DOWNLOAD, wxCommandEvent);
wxDECLARE_EVENT(EVT_MEDIA_ABILITY_CHANGED, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPLOADING, wxCommandEvent);
wxDECLARE_EVENT(EVT_UPLOAD_CHANGED, wxCommandEvent);

namespace Slic3r { namespace GUI { class MediaFilePanel; } }

class PrinterFileSystem : public wxEvtHandler, public boost::enable_shared_from_this<PrinterFileSystem>
{
    friend class Slic3r::GUI::MediaFilePanel;

    enum class Route { Native, Agent };
    explicit PrinterFileSystem(Route route);

public:
    enum {
        SUCCESS                  = Slic3r::GUI::files::SUCCESS,
        CONTINUE                 = Slic3r::GUI::files::CONTINUE,
        ERROR_JSON               = Slic3r::GUI::files::ERROR_JSON,
        ERROR_PIPE               = Slic3r::GUI::files::ERROR_PIPE,
        ERROR_CANCEL             = Slic3r::GUI::files::ERROR_CANCEL,
        ERROR_RES_BUSY           = Slic3r::GUI::files::ERROR_RES_BUSY,
        ERROR_TIME_OUT           = Slic3r::GUI::files::ERROR_TIME_OUT,
        FILE_NO_EXIST            = Slic3r::GUI::files::FILE_NO_EXIST,
        FILE_NAME_INVALID        = Slic3r::GUI::files::FILE_NAME_INVALID,
        FILE_SIZE_ERR            = Slic3r::GUI::files::FILE_SIZE_ERR,
        FILE_OPEN_ERR            = Slic3r::GUI::files::FILE_OPEN_ERR,
        FILE_READ_WRITE_ERR      = Slic3r::GUI::files::FILE_READ_WRITE_ERR,
        FILE_CHECK_ERR           = Slic3r::GUI::files::FILE_CHECK_ERR,
        FILE_TYPE_ERR            = Slic3r::GUI::files::FILE_TYPE_ERR,
        STORAGE_UNAVAILABLE      = Slic3r::GUI::files::STORAGE_UNAVAILABLE,
        API_VERSION_UNSUPPORT    = Slic3r::GUI::files::API_VERSION_UNSUPPORT,
        FILE_EXIST               = Slic3r::GUI::files::FILE_EXIST,
        STORAGE_SPACE_NOT_ENOUGH = Slic3r::GUI::files::STORAGE_SPACE_NOT_ENOUGH,
        FILE_CREATE_ERR          = Slic3r::GUI::files::FILE_CREATE_ERR,
        FILE_WRITE_ERR           = Slic3r::GUI::files::FILE_WRITE_ERR,
        MD5_COMPARE_ERR          = Slic3r::GUI::files::MD5_COMPARE_ERR,
        FILE_RENAME_ERR          = Slic3r::GUI::files::FILE_RENAME_ERR,
        SEND_ERR                 = Slic3r::GUI::files::SEND_ERR,
        PRINTER_UPDATE_REQUIRED  = Slic3r::GUI::files::PRINTER_UPDATE_REQUIRED,
    };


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
        FF_UPLOADING      = 1 << 5, // File uploading
        FF_UPLOADDONE     = 1 << 6, // File upload done
        FF_UPLOADCANCEL   = 1 << 7, // File upload cancel
        FF_THUMNAIL_RETRY = 0x100,  // Thumbnail need retry
    };

    enum UploadStatus
    {
        Uploading = 1 << 0,
        UploadDone = 1 << 1,
        UploadCancel = 1 << 2,
    };

    enum RequestMediaAbilityStatus
    {
        S_SUCCESS,
        S_FAILED
    };

    struct Progress
    {
        wxInt64 size  = 0;
        wxInt64 total = 0;
        int     progress = 0;
    };

    struct Download;
    struct Upload;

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
        // A directory of an OPCP printer's model listing, which opens instead of printing or downloading.
        bool        is_dir = false;

        bool IsSelect() const { return flags & FF_SELECT; }
        bool IsDownload() const { return flags & FF_DOWNLOAD; }
        int DownloadProgress() const;
        std::string Title() const;
        std::string Metadata(std::string const &key, std::string const &dflt) const;

        // Directories first, then the most recent files.
        friend bool operator<(File const & l, File const & r) { return l.is_dir != r.is_dir ? l.is_dir : l.time > r.time; }
    };

    struct UploadFile
    {
        std::string     name;
        std::string     path;
        std::string     select_storage;
        int             flags{0};
        boost::uint32_t size{0};
        boost::uint32_t chunk_size{0}; // KB
        std::unique_ptr<Upload> upload;

        bool IsUploading() const { return flags & FF_UPLOADING; }
        ~UploadFile();
    };

    struct Void {};

    typedef std::vector<File> FileList;
    typedef std::vector<std::string> MediaAbilityList;

    void ListAllFiles();

    void DeleteFiles(size_t index);

    void DownloadFiles(size_t index, std::string const &path);

    void DownloadCheckFiles(std::string const &path);

    bool DownloadCheckFile(size_t index);

    void DownloadCancel(size_t index);

    void FetchModel(size_t index, std::function<void(int, std::string const &)> callback);

    void FetchModelCancel();

    size_t GetCount() const;

    size_t GetIndexAtTime(boost::uint32_t time);

    void ToggleSelect(size_t index);

    void SelectAll(bool select);

    size_t GetSelectCount() const;

    void SetFocusRange(size_t start, size_t count);

    File const &GetFile(size_t index);

    File const &GetFile(size_t index, bool &select);

    // Whether the Storage tab offers to print `file`. An OPCP printer prints only G-code, plain or in a
    // sliced .gcode.3mf (OPCP 07, File types); another printer prints every model file it lists.
    bool IsPrintable(File const &file) const { return !m_opcp || IsOpcpPrintableName(file.name); }
    static bool IsOpcpPrintableName(std::string const &name);

    // Whether the printer left files out of the latest list (OPCP 07, Listing a directory).
    bool IsListTruncated() const { return m_list_truncated; }

    // The directory of an OPCP printer's `gcodes` root that the model listing shows, relative to the
    // root: "" for the root itself. Entering another lists it at once.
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

    void Attached();

    void Start();

    void Retry();

    // Stops storage for a network plugin reload and ignores Start()/Retry() until Resume(),
    // so pending callbacks cannot reopen the backend before the reload completes.
    void Suspend();

    void Resume();

    void SetUrl(std::string const &url);

    void SetAgentTarget(std::string const &dev_id, Slic3r::GUI::files::ResolveFiles resolve);

    void Stop(bool quit = false);

    boost::uint32_t RequestMediaAbility(int api_version);

    void RequestUploadFile();

    MediaAbilityList GetMediaAbilityList() const;

    void SetUploadFile(const std::string& path, const std::string& name, const std::string& select_storage);

    void CancelUploadTask(bool send_cancel_req = true);

private:
    void BuildGroups();

    void UpdateGroupSelect();

    void DeleteFilesContinue();

    void DownloadNextFile();

    void UpdateFocusThumbnail();

    static bool ParseThumbnail(File &file);

    static bool ParseThumbnail(File &file, std::istream &is);

    static void ParseMetadata(File &file, Slic3r::GUI::files::CardMetadata const &meta);

    void UpdateFocusThumbnail2(std::shared_ptr<std::vector<File>> files, int type);

    void FileRemoved(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path);

    std::pair<FileList &, size_t> FindFile(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path);

    void SendChangedEvent(wxEventType type, size_t index = (size_t)-1, std::string const &str = {}, long extra = 0);

    Slic3r::GUI::IPrinterFileBackend* active_backend() const { return m_active_backend.load(std::memory_order_acquire); }
    Slic3r::GUI::IPrinterFileBackend* ensure_native_backend_locked();
    Slic3r::GUI::IPrinterFileBackend* ensure_agent_backend_locked(Slic3r::GUI::files::ResolveFiles resolve);

private:
    using Handler = std::function<int(int, Slic3r::GUI::files::Unpack const &)>;
    struct Pending
    {
        Slic3r::GUI::files::Unpack unpack;
        Handler                    handler;
    };
    struct ConnectionTarget
    {
        Slic3r::GUI::IPrinterFileBackend* backend = nullptr;
        std::string                       value;
    };
    struct QueuedMessage
    {
        bool                             is_target = false;
        ConnectionTarget                 target;
        Slic3r::GUI::files::Outgoing     outgoing;
    };

    template<typename T> using Translator = std::function<int(Slic3r::GUI::files::Body const &, T &)>;

    template<typename T> boost::uint32_t SendRequest(Slic3r::GUI::files::Request request, Translator<T> const &translator, Callback<T> const &callback)
    {
        auto c = [translator, callback, this](int result, Slic3r::GUI::files::Unpack const &unpack) -> int
        {
            T t;
            if (result == 0 || result == CONTINUE || result == FILE_EXIST) {
                try {
                    int n = 0;
                    if (translator != nullptr) {
                        Slic3r::GUI::files::Body body = unpack();
                        n = translator(body, t);
                    }
                    result = n == 0 ? result : n;
                }
                catch (...) {
                    result = ERROR_JSON;
                }
            }
            PostCallback<T>(callback, result, t);
            return result;
        };
        return SendRequest(std::move(request), c);
    }

    boost::uint32_t SendRequest(Slic3r::GUI::files::Request request, Handler callback);

    void CancelRequest(boost::uint32_t seq);

    void CancelRequests(std::vector<boost::uint32_t> const &seqs);

    void CancelRequests2(std::vector<boost::uint32_t> const & seqs);

    void RecvMessageThread();

    void HandleResponse(boost::unique_lock<boost::mutex> &l);

    void Reconnect(boost::unique_lock<boost::mutex> & l, int result);

    template <typename T>
    void PostCallback(Callback<T> const& callback, int result, T const& resp)
    {
        PostCallback([=] { callback(result, resp); });
    }

    void PostCallback(std::function<void(void)> const & callback);

    int UploadFileTask(std::shared_ptr<UploadFile> upload_file, boost::uint64_t seq, Slic3r::GUI::files::Outgoing &outgoing);

protected:
    FileType m_file_type = F_INVALID_TYPE;
    std::string m_file_storage;
    GroupMode m_group_mode = G_NONE;
    FileList m_file_list;
    std::map<std::pair<FileType, std::string>, FileList> m_file_list_cache;
    std::vector<size_t> m_group_year;
    std::vector<size_t> m_group_month;
    std::vector<int> m_group_flags;
    std::shared_ptr<UploadFile> m_upload_file;

private:
    size_t m_select_count = 0;
    size_t m_lock_start = 0;
    size_t m_lock_end   = 0;
    int m_task_flags = 0;


private:
    std::unique_ptr<Slic3r::GUI::IPrinterFileBackend> m_native_backend;
    std::unique_ptr<Slic3r::GUI::IPrinterFileBackend> m_agent_backend;
    std::atomic<Slic3r::GUI::IPrinterFileBackend*> m_active_backend{nullptr};
    std::atomic_bool m_connected{false};
    bool m_quit = false;
    boost::uint32_t m_sequence = 0;
    boost::uint32_t m_download_seq = 0;
    boost::uint32_t m_fetch_model_seq = 0;
    boost::uint32_t m_upload_seq = 0;
    std::deque<QueuedMessage> m_messages;
    std::deque<std::optional<Pending>> m_callbacks;
    std::atomic_bool m_stopped{true};
    std::atomic_bool m_suspended{false};
    boost::mutex m_mutex;
    boost::condition_variable m_cond;
    boost::thread m_recv_thread;
    Status m_status;
    int m_last_error = 0;
    bool m_opcp = false;
    bool m_list_truncated = false;
    std::string m_directory;

    MediaAbilityList m_media_ability_list;
    std::map<boost::uint32_t, std::function<int(Slic3r::GUI::files::Outgoing &)>> m_produce_message_cb_map;
};

#endif // !slic3r_GUI_PrinterFileSystem_h_
