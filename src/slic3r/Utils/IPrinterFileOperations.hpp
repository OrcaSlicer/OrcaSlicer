#pragma once

#include "PrinterAgentErrors.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// The printer storage a file call reads: the G-code files the printer prints from, or the timelapse
// videos it records, which a client lists, downloads and deletes (OPCP 07, Timelapse).
enum class PrinterFileRoot { GCodes, Timelapse };

// A legacy protocol may address a file by bare name (an old timelapse entry with no path) instead of
// by its path relative to the root. Operations that change or read one file carry this distinction.
enum class PrinterFileIdentifierKind { Path, Name };

struct PrinterFileIdentifier {
    std::string               value;
    PrinterFileIdentifierKind kind = PrinterFileIdentifierKind::Path;
};

struct PrinterFileEntry {
    std::string   path;      // relative to its root, e.g. "sub/foo.gcode"; empty for a legacy name-only entry
    std::string   name;      // basename for display
    std::uint64_t size = 0;  // bytes
    std::int64_t  modified = 0; // unix seconds
    bool          is_dir = false; // a directory of the listed one, which a listing of its path shows
    // Whether `path` is a real path or this is a legacy name-only entry (timelapse files on old firmware).
    PrinterFileIdentifierKind identifier_kind = PrinterFileIdentifierKind::Path;
};

// Moonraker per-file metadata: print time and filament usage. Missing fields are 0.
struct PrinterFileMetadata {
    int    estimated_time = 0;   // seconds
    double filament_total = 0;   // millimetres
    double filament_weight = 0;  // grams
    // The plates a sliced project holds G-code for, the N of each Metadata/plate_<N>.gcode, ascending;
    // empty for a plain G-code (OPCP 07, File metadata).
    std::vector<int> plates;
    // Provider-native model presentation found in a model archive, for clients that can fetch its
    // thumbnail and subfile archive. Empty when the provider has no archive metadata.
    std::string              title;
    std::string              thumbnail;         // archive key, e.g. "Metadata/plate_1.png"
    std::vector<std::string> plate_thumbnails; // archive keys of each plate's thumbnail
};

// Where the Storage tab's print action gets a model's contents: start the file already stored on the
// printer, read the model archive through the legacy file protocol, or not print it at all.
enum class StoredPrintMode {
    NoPrint,
    ModelArchive,
    StoredPath,
};

// Printer-storage actions beyond the typed file operations: printing a file already stored on the
// printer, reading its print history, and checking or freeing timelapse storage space. Agents must
// answer from cached state without network I/O.
struct PrinterStorageActions {
    StoredPrintMode stored_print = StoredPrintMode::NoPrint;
    bool print_history = false;
    bool timelapse_space = false;
    bool allow_model_download = true;
    bool allow_all_listed_models = false;
    std::string internal_storage_selector;
    std::string placeholder_asset;
};

// A request to start a file already stored on the printer, naming the device, storage-relative path,
// plate and connection type the provider needs to dispatch it.
struct PrinterStoredPrintRequest {
    std::string dev_id;
    std::string path;
    int plate_index = 0;
    std::string connection_type;
};

// The printer-storage operations an agent implements for one device, so callers do not infer
// support from a feature flag or a protocol name.
struct PrinterFileCapabilities {
    bool list = false;
    bool thumbnail = false;
    bool read = false;
    bool remove = false;
    bool metadata = false;
    bool read_project = false;
    bool move = false;
    bool mkdir = false;
    bool rmdir = false;
    bool directories = false;
    // Whether a listing is a snapshot rather than a page of a paged listing. A snapshot reply marked
    // `truncated` means the snapshot is incomplete, not that another page can be requested.
    bool list_is_snapshot = false;
};

// The outcome of retrying a preparation that already ran. Handled means the implementation completes
// it through the callbacks it retained from prepare_printer_file_connection(), possibly before
// returning. NotHandled makes the caller start a fresh preparation.
enum class PrinterFileRetry { NotHandled, Handled };

// The printer-storage connection state for one device, as the filesystem reports it while a
// connection is prepared or waiting. It is transient UI state, not authentication or transport
// state.
struct PrinterFileConnectionInfo
{
    bool        waiting_enable  = false; // waiting for the user to enable file access on the printer
    bool        waiting_support = false; // waiting for the printer to report file browsing support
    std::string status;                  // reason the connection cannot proceed, empty when it can
};

// Reports the connection info when preparation chose its branch and whenever it changes later.
using PrinterFileConnectionInfoFn = std::function<void(PrinterFileConnectionInfo)>;

// Reports the status text when an asynchronous connection attempt fails.
using PrinterFileConnectionErrorFn = std::function<void(const std::string&)>;

// Async listing of one page of a directory of the printer's roots: its files and the directories in
// it, newest first. The return value reports whether the request was dispatched; `callback` is invoked
// once with the result, and with `truncated` set when entries after the page's last were left out,
// which a request from an offset raised by the page's entries reads (OPCP 07, Listing a directory).
using PrinterFileListFn = std::function<void(int result, std::vector<PrinterFileEntry> files, bool truncated)>;

// Async fetch of one file's picture: a G-code file's embedded thumbnail, or the picture stored
// beside a timelapse video. `image` is the raw image bytes (empty when the file has none);
// result reports dispatch/transfer.
using PrinterFileThumbnailFn = std::function<void(int result, std::string image)>;

// One range of a printer file being read: its bytes from `offset`, in order. Called on the
// transfer's own thread; returning false stops the read. Without bytes it only asks whether to go
// on, while the printer keeps the read waiting.
using PrinterFileChunkFn = std::function<bool(std::uint64_t offset, std::string bytes)>;
// The outcome of a read that started, invoked once on the transfer's own thread after its last
// range. A read that cannot start reports its error as read_printer_file's result instead.
using PrinterFileReadFn = std::function<void(int result)>;

// Async deletion of one printer G-code file. `result` reports dispatch and outcome.
using PrinterFileDeleteFn = std::function<void(int result)>;

// Async deletion of several files of one root (OPCP 07, Deleting several files). `failed` lists the
// entries not known to be deleted, exactly as sent; every other entry was deleted or was already
// gone. `answered` says whether the printer replied, and `result` is 0 when every path is known
// deleted, or negative on a refusal, a storage failure or a transport error.
struct PrinterFileDeleteOutcome
{
    bool                     answered = false;
    int                      result   = 0;
    std::string              reason;
    std::vector<std::string> failed;
};
using PrinterFileDeleteBatchFn = std::function<void(const PrinterFileDeleteOutcome& outcome)>;

// Async fetch of one G-code file's Moonraker metadata. `meta` fields default to 0.
using PrinterFileMetadataFn = std::function<void(int result, PrinterFileMetadata meta)>;

// A request to fetch one stored file's lightweight model archive, preserving its root, path or
// legacy name, and listed size.
struct PrinterModelArchiveRequest {
    std::string dev_id;
    PrinterFileRoot root = PrinterFileRoot::GCodes;
    PrinterFileIdentifier file;
    std::uint64_t size = 0;
};
using PrinterFileCancelledFn = std::function<bool()>;

// Async fetch of the lightweight model archive (the archive members a provider needs for stored
// printing: relationships, model and metadata configs, plus plate thumbnails) without downloading
// the G-code body. `archive` is the provider's archive bytes when result is 0.
using PrinterFileModelArchiveFn = std::function<void(int result, std::string archive)>;

// One entry of a files.metadata reply to several files (OPCP 07, Metadata of several files).
struct PrinterFileMetadataEntry
{
    std::string        path;
    int                result = 0; // 0, or negative as for one file
    std::string        reason;
    PrinterFileMetadata meta;
};

// Async fetch of several files' metadata of one root. `request_result` reports dispatch and whether
// the reply was usable; `result` is the reply's top-level result (0 when every handled entry
// succeeded, otherwise the first failed entry's code), and `deferred` lists the entries the printer
// did not reach, which the caller asks for again.
struct PrinterFileMetadataBatch
{
    int                                 request_result = 0;
    int                                 result         = 0;
    std::string                         reason;
    std::vector<PrinterFileMetadataEntry> results;
    std::vector<std::string>            deferred;
};
using PrinterFileMetadataBatchFn = std::function<void(const PrinterFileMetadataBatch& outcome)>;

// Async read of one file of the running job's project: its bytes, empty unless result is success.
using PrinterProjectFileFn = std::function<void(int result, std::string bytes)>;

// The answer to a command that changes the printer's storage: a move, or a directory made or removed
// (OPCP 07, Deleting and moving files). `answered` says whether the printer replied; its `result` is
// then 0 when it did the change, or its negative code with its `reason` when it refused. Without a
// reply, `result` is the network error that stopped the command.
struct PrinterFileChange {
    bool        answered = false;
    int         result   = 0;
    std::string reason;
    // The reply's device condition err_code, 0 when it named none (OPCP 03, Reply fields).
    std::uint32_t err_code = 0;
};
using PrinterFileChangeFn = std::function<void(PrinterFileChange change)>;

class IPrinterFileOperations
{
public:
    virtual ~IPrinterFileOperations() = default;

    /**
     * What this agent implements for the printer's storage. Agents must answer from cached state
     * without network I/O.
     */
    virtual PrinterFileCapabilities file_capabilities(const std::string& dev_id) const
    {
        (void) dev_id;
        return {};
    }

    /**
     * The current file-connection state of `dev_id`, answered from cached state without network
     * I/O. The default reports no waiting flags and no status: a connection ready to browse, for
     * agents whose file operations need no connection preparation.
     */
    virtual PrinterFileConnectionInfo printer_file_connection_info(const std::string& dev_id) const
    {
        (void) dev_id;
        return {};
    }

    /**
     * Prepare the printer-storage connection for `dev_id`. `enabled` is false while the printer
     * is not ready, so the implementation waits for the device instead of choosing a destination.
     * Report connection info through `done` once the branch is chosen, and again when an
     * asynchronous attempt changes it; report an asynchronous failure's status text through
     * `on_failure` at most once. The default completes immediately with no waiting flags, for
     * agents whose file operations need no connection preparation.
     */
    virtual void prepare_printer_file_connection(const std::string& dev_id, bool enabled,
                                                 PrinterFileConnectionInfoFn done,
                                                 PrinterFileConnectionErrorFn on_failure)
    {
        (void) dev_id;
        (void) enabled;
        (void) on_failure;
        if (done)
            done(PrinterFileConnectionInfo{});
    }

    /**
     * Retry a preparation that was waiting for the printer or that failed. Handled guarantees the
     * preparation completes through the callbacks retained from prepare_printer_file_connection(),
     * including a synchronous completion; NotHandled (the default) makes the caller start a fresh
     * preparation through prepare_printer_file_connection().
     */
    virtual PrinterFileRetry retry_printer_file_connection(const std::string& dev_id)
    {
        (void) dev_id;
        return PrinterFileRetry::NotHandled;
    }

    /**
     * Forget the connection state of `dev_id`: cancel an in-flight preparation and clear its
     * waiting flags and status when the device is switched or the filesystem is replaced.
     */
    virtual void reset_printer_file_connection(const std::string& dev_id) { (void) dev_id; }

    /**
     * List the directory `path` of one of the printer's roots ("" for the root itself), newest first
     * and from the `offset`-th entry, delivered asynchronously via callback. Agents without a file
     * listing report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                                   PrinterFileListFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) offset; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * List with an explicit storage selector (empty for the provider's default, or an opaque
     * storage token from the provider's own discovery). The default ignores the selector and
     * calls list_printer_files without it, preserving older agents.
     */
    virtual int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                                   const std::string& path, std::size_t offset, PrinterFileListFn callback)
    {
        (void) storage;
        return list_printer_files(dev_id, root, path, offset, std::move(callback));
    }

    /**
     * Fetch one file's picture, delivered asynchronously via callback: empty for a file without one, and
     * BAMBU_NETWORK_ERR_FILE_NOT_EXIST when the printer has no such file. Agents without thumbnail support
     * report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                           PrinterFileThumbnailFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Fetch a picture, preserving whether the file is addressed by path or by bare legacy name and
     * allowing `thumbnail` to name a picture other than the default thumbnail (a model archive's
     * real thumbnail key). The default ignores both and calls the path-only overload.
     */
    virtual int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root,
                                           const PrinterFileIdentifier& file, const std::string& thumbnail,
                                           PrinterFileThumbnailFn callback)
    {
        (void) thumbnail;
        return get_printer_file_thumbnail(dev_id, root, file.value, std::move(callback));
    }

    /**
     * Read one file of the printer, `size` bytes as its listing gives, a range at a time.
     * Agents without file transfers report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                                  PrinterFileChunkFn chunk, PrinterFileReadFn done)
    {
        (void) dev_id; (void) root; (void) path; (void) size; (void) chunk; (void) done;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Read one file preserving whether it is addressed by path or bare legacy name. The default
     * forwards the value to the path-only overload.
     */
    virtual int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                  std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
    {
        return read_printer_file(dev_id, root, file.value, size, std::move(chunk), std::move(done));
    }

    /**
     * Delete one file of the printer, delivered asynchronously via callback.
     * Agents without file deletion report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Delete one file preserving whether it is addressed by path or bare legacy name. The default
     * forwards the value to the path-only overload.
     */
    virtual int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                    PrinterFileDeleteFn callback)
    {
        return delete_printer_file(dev_id, root, file.value, std::move(callback));
    }

    /**
     * Whether the printer accepts `paths`, several files in one files.delete or files.metadata
     * request (OPCP 04, Capability flags: support_files_batch).
     */
    virtual bool supports_files_batch(const std::string& dev_id) const
    {
        (void) dev_id;
        return false;
    }

    /**
     * Delete several files of one root in one or more files.delete requests, delivered
     * asynchronously via callback. Agents without batch deletion report
     * ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                     PrinterFileDeleteBatchFn callback)
    {
        (void) dev_id; (void) root; (void) paths; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Delete several files preserving each file's identifier kind. The default maps the values to
     * the path-only overload, preserving older agents.
     */
    virtual int delete_printer_files(const std::string& dev_id, PrinterFileRoot root,
                                     const std::vector<PrinterFileIdentifier>& files,
                                     PrinterFileDeleteBatchFn callback)
    {
        std::vector<std::string> values;
        values.reserve(files.size());
        for (const PrinterFileIdentifier& file : files)
            values.push_back(file.value);
        return delete_printer_files(dev_id, root, values, std::move(callback));
    }

    /**
     * Fetch one G-code file's Moonraker metadata (print time and filament usage),
     * delivered asynchronously via callback. Agents without metadata support
     * report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Fetch the metadata of several files of one root in one or more files.metadata requests,
     * delivered asynchronously via callback. Agents without batch metadata report
     * ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                                PrinterFileMetadataBatchFn callback)
    {
        (void) dev_id; (void) root; (void) paths; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Fetch the lightweight model archive needed to start a stored print without downloading the
     * G-code body. Agents without a subfile protocol leave this unsupported and callers may fall
     * back to reading the file. `cancelled` is polled during the transfer; `done` keeps the old
     * result-and-archive callback shape.
     */
    virtual int fetch_printer_model_archive(PrinterModelArchiveRequest request,
                                            PrinterFileCancelledFn cancelled,
                                            PrinterFileModelArchiveFn done)
    {
        (void) request; (void) cancelled; (void) done;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Read the file `rel_path` inside the project the printer's running job was started from, such as
     * "Metadata/slice_info.config", delivered asynchronously via callback:
     * BAMBU_NETWORK_ERR_FILE_NOT_EXIST when the printer has no such file. Agents without it report
     * ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual int read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback)
    {
        (void) dev_id; (void) rel_path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * Change the printer's G-code storage, its answer delivered asynchronously via callback: move or
     * rename the file `path` to `to`, make the directory `path`, or remove the empty directory `path`.
     * Agents without the command report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, and so does the callback.
     */
    virtual int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) to; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    virtual int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    virtual int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }

    /**
     * The printer-storage actions beyond the typed file operations, answered from cached state
     * without network I/O.
     */
    virtual PrinterStorageActions storage_actions(const std::string& dev_id) const
    {
        (void) dev_id;
        return {};
    }

    /**
     * Start a file already stored on the printer. The default reports unsupported; the neutral
     * request shape lets providers implement it without the legacy PrintParams surface.
     */
    virtual int start_stored_print(const PrinterStoredPrintRequest& request)
    {
        (void) request;
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
};

} // namespace Slic3r
