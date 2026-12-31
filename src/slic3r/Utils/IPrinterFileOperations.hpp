#pragma once

#include "AgentResult.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Slic3r {

// The printer storage a file call reads: the G-code files the printer prints from, or the timelapse
// videos it records, which a client lists, downloads and deletes (OPCP 07, Timelapse).
enum class PrinterFileRoot { GCodes, Timelapse };

struct PrinterFileEntry {
    std::string   path;      // relative to its root, e.g. "sub/foo.gcode"
    std::string   name;      // basename for display
    std::uint64_t size = 0;  // bytes
    std::int64_t  modified = 0; // unix seconds
    bool          is_dir = false; // a directory of the listed one, which a listing of its path shows
};

// Moonraker per-file metadata: print time and filament usage. Missing fields are 0.
struct PrinterFileMetadata {
    int    estimated_time = 0;   // seconds
    double filament_total = 0;   // millimetres
    double filament_weight = 0;  // grams
    // The plates a sliced project holds G-code for, the N of each Metadata/plate_<N>.gcode, ascending;
    // empty for a plain G-code (OPCP 07, File metadata).
    std::vector<int> plates;
};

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
     * List the directory `path` of one of the printer's roots ("" for the root itself), newest first
     * and from the `offset`-th entry, delivered asynchronously via callback. Agents without a file
     * listing report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                                           PrinterFileListFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) offset; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Fetch one file's picture, delivered asynchronously via callback: empty for a file without one, and
     * BAMBU_NETWORK_ERR_FILE_NOT_EXIST when the printer has no such file. Agents without thumbnail support
     * report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                   PrinterFileThumbnailFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Read one file of the printer, `size` bytes as its listing gives, a range at a time.
     * Agents without file transfers report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                                          PrinterFileChunkFn chunk, PrinterFileReadFn done)
    {
        (void) dev_id; (void) root; (void) path; (void) size; (void) chunk; (void) done;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Delete one file of the printer, delivered asynchronously via callback.
     * Agents without file deletion report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback)
    {
        (void) dev_id; (void) root; (void) path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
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
    virtual AgentResult delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                             PrinterFileDeleteBatchFn callback)
    {
        (void) dev_id; (void) root; (void) paths; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Fetch one G-code file's Moonraker metadata (print time and filament usage),
     * delivered asynchronously via callback. Agents without metadata support
     * report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult get_printer_file_metadata(const std::string& dev_id, const std::string& path, PrinterFileMetadataFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Fetch the metadata of several files of one root in one or more files.metadata requests,
     * delivered asynchronously via callback. Agents without batch metadata report
     * ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                                        PrinterFileMetadataBatchFn callback)
    {
        (void) dev_id; (void) root; (void) paths; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Read the file `rel_path` inside the project the printer's running job was started from, such as
     * "Metadata/slice_info.config", delivered asynchronously via callback:
     * BAMBU_NETWORK_ERR_FILE_NOT_EXIST when the printer has no such file. Agents without it report
     * ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED.
     */
    virtual AgentResult read_project_file(const std::string& dev_id, const std::string& rel_path, PrinterProjectFileFn callback)
    {
        (void) dev_id; (void) rel_path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }

    /**
     * Change the printer's G-code storage, its answer delivered asynchronously via callback: move or
     * rename the file `path` to `to`, make the directory `path`, or remove the empty directory `path`.
     * Agents without the command report ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, and so does the callback.
     */
    virtual AgentResult move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) to; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    virtual AgentResult make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
    virtual AgentResult remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback)
    {
        (void) dev_id; (void) path; (void) callback;
        return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    }
};

} // namespace Slic3r
