#pragma once

#include "BBLPrinterTransport.hpp"
#include "IPrinterFileOperations.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace Slic3r {

class BBLPrinterTransport;

// One device's private Bambu native file protocol session: tunnel lifetime, framing, request
// encoding/decoding, worker thread, retries and staged connection preparation. It is owned by
// BBLPrinterAgent and never exposed as a backend or connection interface.
class BBLPrinterFileSession : public std::enable_shared_from_this<BBLPrinterFileSession>
{
public:
    BBLPrinterFileSession(std::string dev_id, std::shared_ptr<BBLPrinterTransport> transport);
    ~BBLPrinterFileSession();

    BBLPrinterFileSession(const BBLPrinterFileSession&)            = delete;
    BBLPrinterFileSession& operator=(const BBLPrinterFileSession&) = delete;

    void shutdown();
    bool is_shutdown() const;
    void set_main_queue(std::function<void(std::function<void()>)> queue);

    PrinterFileConnectionInfo connection_info() const;
    bool                      last_enabled() const;
    void prepare_connection(const BblTransportDeviceInfo& device, bool enabled,
                            PrinterFileConnectionInfoFn done,
                            PrinterFileConnectionErrorFn on_failure,
                            std::function<void()> retry_requested);
    PrinterFileRetry prepare_retry(const BblTransportDeviceInfo& device, bool enabled);
    // Whether this live session still holds the preparation callbacks a retry completes through.
    bool can_retry() const;
    // A standalone file operation (for example a project-file read started outside the Storage
    // browser) asks for a transparent preparation. Returns true when this call claimed the request;
    // the caller must then run take_scheduled_preparation() on the main thread before
    // prepare_transparent(). A healthy prepared session or an already active preparation returns false.
    bool begin_transparent_preparation();
    bool take_scheduled_preparation();
    void prepare_transparent(const BblTransportDeviceInfo& device, bool enabled,
                             std::function<void()> retry_requested = {});
    void reset_connection();

    int list_printer_files(PrinterFileRoot root, const std::string& storage, const std::string& path,
                           std::size_t offset, PrinterFileListFn callback);
    int get_printer_file_thumbnail(PrinterFileRoot root, const PrinterFileIdentifier& file,
                                   const std::string& thumbnail, PrinterFileThumbnailFn callback);
    int read_printer_file(PrinterFileRoot root, const PrinterFileIdentifier& file, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done);
    int delete_printer_file(PrinterFileRoot root, const PrinterFileIdentifier& file,
                            PrinterFileDeleteFn callback);
    int delete_printer_files(PrinterFileRoot root, const std::vector<PrinterFileIdentifier>& files,
                             PrinterFileDeleteBatchFn callback);
    int get_printer_file_metadata(const std::string& path, PrinterFileMetadataFn callback);
    int get_printer_file_metadata_batch(PrinterFileRoot root, const std::vector<std::string>& paths,
                                        PrinterFileMetadataBatchFn callback);
    int fetch_printer_model_archive(const std::string& path, const std::vector<std::string>& plate_thumbnails,
                                    PrinterFileModelArchiveFn callback);
    int read_project_file(const std::string& rel_path, PrinterProjectFileFn callback);

    // Decodes one native file-list reply into the sorted, newest-first snapshot for `root`.
    // `truncated` is the printer's own flag that the snapshot is incomplete; it never asks for
    // another wire request. `offset` skips entries of the sorted snapshot.
    static bool decode_file_list(const nlohmann::json& reply, PrinterFileRoot root, std::size_t offset,
                                 std::vector<PrinterFileEntry>& entries, bool& truncated);
    // Reads lightweight model-archive metadata: only sliced plates, numbered one-based.
    static bool parse_model_archive_metadata(const std::string& bytes, PrinterFileMetadata& meta);

private:
    friend struct BBLPrinterFileSessionTestAccess;
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Test-only seam: installs a pending read and injects native tunnel samples into the session
// without opening a native tunnel, so tests exercise the real frame ownership and reset code.
struct BBLPrinterFileSessionTestAccess
{
    struct FrameParts
    {
        std::string header;
        std::string payload;
    };

    static void install_pending_read(BBLPrinterFileSession& session, std::uint32_t sequence,
                                     PrinterFileChunkFn chunk, PrinterFileReadFn done);
    // Installs or reconnects the session target, advancing its epoch without starting a worker.
    static void set_target(BBLPrinterFileSession& session, const std::string& url);
    static void inject_sample(BBLPrinterFileSession& session, const std::string& sample);
    static FrameParts split_frame(const std::string& sample);
    static std::uint64_t target_epoch(const BBLPrinterFileSession& session);
    static bool          has_pending(const BBLPrinterFileSession& session, std::uint32_t sequence);
    static std::size_t   pending_count(const BBLPrinterFileSession& session);
    static std::size_t   send_queue_size(const BBLPrinterFileSession& session);
};

// Live BBL file sessions are registered so plug-in unload can stop and join every file-session
// worker before the source/networking module is unloaded.
void register_bbl_printer_file_session(const std::shared_ptr<BBLPrinterFileSession>& session);
void shutdown_all_bbl_printer_file_sessions();

} // namespace Slic3r
