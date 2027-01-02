// wxWidgets on Windows needs the common dialog/USER declarations before OCCT hides them.
#include <ios>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/directory.hpp>
#include "catch2/catch_test_macros.hpp"
#include <wx/gdicmn.h>
#include <libslic3r/Utils.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/make_shared_object.hpp>
#include "catch2/generators/catch_generators.hpp"
#include "catch2/catch_message.hpp"
#include <boost/filesystem/operations.hpp>
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <CommCtrl.h>
#endif

#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <slic3r/GUI/Printer/PrinterFileSystem.h>
#include <slic3r/GUI/Printer/PrinterStorageTypes.hpp>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/PrinterAgentErrors.hpp>

#include <nlohmann/json.hpp>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/image.h>
#include <wx/init.h>
#include <wx/string.h>
#include <wx/utils.h>

#include "test_utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/make_shared.hpp>
#include <boost/smart_ptr.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

// Printer-file network result values, grouped by the cause the filesystem maps them to.
constexpr int NetworkErrConnectionToServerFailed = -6020;
constexpr int NetworkErrFileNotExist             = -14;
constexpr int NetworkErrInvalidResult            = -19;
constexpr int NetworkErrCanceled                 = -18;
constexpr int NetworkErrTimeout                  = -17;

PrinterFileEntry entry(std::string path, std::uint64_t size, std::int64_t modified)
{
    PrinterFileEntry file;
    const auto       slash = path.rfind('/');
    file.path     = path;
    file.name     = slash == std::string::npos ? path : path.substr(slash + 1);
    file.size     = size;
    file.modified = modified;
    return file;
}

PrinterFileEntry folder(std::string path)
{
    PrinterFileEntry dir = entry(std::move(path), 4096, 1690000000);
    dir.is_dir           = true;
    return dir;
}

PrinterFileEntry legacy_entry(std::string name, std::uint64_t size, std::int64_t modified)
{
    PrinterFileEntry file;
    file.name            = std::move(name);
    file.path            = {};
    file.size            = size;
    file.modified        = modified;
    file.identifier_kind = PrinterFileIdentifierKind::Name;
    return file;
}

std::string read_bytes(std::string const &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string read_bytes(boost::filesystem::path const &path)
{
    return read_bytes(path.string());
}

void write_bytes(boost::filesystem::path const &path, std::string const &data)
{
    std::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

bool has_part_file(boost::filesystem::path const &dir)
{
    boost::system::error_code ec;
    for (boost::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".part")
            return true;
    return false;
}

std::string make_png_bytes()
{
    wxImage image(2, 2);
    image.SetRGB(0, 0, 255, 0, 0);
    image.SetRGB(1, 0, 0, 255, 0);
    image.SetRGB(0, 1, 0, 0, 255);
    image.SetRGB(1, 1, 255, 255, 0);
    ScopedTemporaryFile file(".png");
    REQUIRE(image.SaveFile(wxString::FromUTF8(file.string()), wxBITMAP_TYPE_PNG));
    return read_bytes(file.path());
}

template <typename Base>
class FakeFileOperations : public Base
{
public:
    struct MetadataBatchCall
    {
        std::string              dev_id;
        PrinterFileRoot          root;
        std::vector<std::string> paths;
    };

    struct DeleteBatchCall
    {
        PrinterFileRoot                   root;
        PrinterFileIdentifierKind         kind = PrinterFileIdentifierKind::Path;
        std::vector<PrinterFileIdentifier> files;
        std::vector<std::string>          paths;
    };

    struct ThumbnailCall
    {
        PrinterFileRoot          root;
        PrinterFileIdentifier    file;
        std::string              thumbnail;
    };

    struct ReadCall
    {
        PrinterFileRoot       root;
        PrinterFileIdentifier file;
    };

    struct DeleteCall
    {
        PrinterFileRoot       root;
        PrinterFileIdentifier file;
    };

    struct ChangeCall
    {
        std::string kind;
        std::string dev_id;
        std::string path;
        std::string to;
    };

    // File capabilities and connection lifecycle
    PrinterFileCapabilities      capabilities;
    PrinterFileConnectionInfo    current_connection_info;
    bool                         prepare_invoke = true;
    bool                         prepare_defer  = false;
    PrinterFileConnectionInfo    prepare_info;
    std::string                  prepare_failure;
    std::vector<std::pair<std::string, bool>> prepare_calls;
    PrinterFileConnectionInfoFn  pending_prepare_done;
    PrinterFileConnectionErrorFn pending_prepare_failure;
    PrinterFileConnectionInfo    retry_info;
    bool                         retry_invokes = false;
    bool                         retry_uses_default = false;
    PrinterFileRetry             retry_result = PrinterFileRetry::Handled;
    int                          retry_calls   = 0;
    int                          reset_calls   = 0;
    std::string                  last_reset_dev;

    // Listing
    std::vector<PrinterFileEntry>                        gcodes;
    std::vector<PrinterFileEntry>                        timelapse;
    std::map<std::string, std::vector<PrinterFileEntry>> folders;

    bool                                               refuse = false;
    std::size_t                                        page = 0;
    bool                                               ignore_offset = false;
    std::size_t                                        overlap = 0;
    std::size_t                                        fail_from = static_cast<std::size_t>(-1);
    int                                                list_error = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    std::map<PrinterFileRoot, int>                     root_list_errors;
    int                                                list_return = 0;
    bool                                               list_defer = false;
    PrinterFileListFn                                  pending_list;
    bool                                               truncated = false;
    std::vector<std::size_t>                           offsets;
    std::vector<std::pair<PrinterFileRoot, std::string>> listed;
    std::vector<std::string>                           list_storages;
    std::string                                        last_dev_id;

    // Pictures
    std::map<std::string, std::string> pictures;
    std::map<std::string, int>         picture_results;
    int                                thumbnail_return = 0;
    bool                               thumbnail_invoke = true;
    bool                               thumbnail_defer = false;
    PrinterFileThumbnailFn             pending_thumbnail;
    std::vector<PrinterFileRoot>       picture_roots;
    std::vector<std::string>           picture_paths;
    std::vector<ThumbnailCall>         thumbnail_calls;

    // Download / archive reads
    std::map<std::string, std::string> contents;
    std::map<std::string, int>         read_done_results;
    std::uint64_t                      range = 4;
    bool                               read_invoke = true;
    bool                               read_defer = false;
    int                                read_return = 0;
    PrinterFileChunkFn                 pending_chunk;
    PrinterFileReadFn                  pending_done;
    std::vector<std::uint64_t>         read_sizes;
    std::vector<std::pair<PrinterFileRoot, std::string>> reads;
    std::vector<ReadCall>              read_calls;

    // Model archive fetch
    bool                               archive_supported = false;
    bool                               archive_invoke = true;
    int                                archive_result = 0;
    int                                archive_return = 0;
    std::string                        archive_bytes;
    PrinterFileModelArchiveFn          pending_archive;
    PrinterFileCancelledFn             pending_cancelled;
    std::vector<PrinterModelArchiveRequest> archive_requests;

    PrinterFileListFn take_list_callback() { return std::move(pending_list); }
    PrinterFileChunkFn take_chunk_callback() { return std::move(pending_chunk); }
    PrinterFileReadFn take_done_callback() { return std::move(pending_done); }
    void clear_deferred()
    {
        pending_list        = {};
        pending_chunk       = {};
        pending_done        = {};
        pending_prepare_done = {};
        pending_prepare_failure = {};
        pending_metadata    = {};
        pending_thumbnail   = {};
        pending_archive     = {};
        pending_cancelled   = {};
        pending_delete      = {};
        pending_delete_batch = {};
    }

    // Metadata
    PrinterFileMetadata                        meta;
    std::map<std::string, PrinterFileMetadata> metadata_by_path;
    std::map<std::string, int>                 metadata_result_by_path;
    bool                                       metadata_invoke = true;
    PrinterFileMetadataFn                      pending_metadata;
    bool                                       metadata_batch_invoke = true;
    bool                                       metadata_batch_defer_all = false;
    std::vector<std::string>                   metadata_batch_deferred;
    std::set<std::string>                      metadata_defer_once;
    std::vector<PrinterFileMetadataEntry>      metadata_batch_extra_results;
    int                                        metadata_return = 0;
    int                                        metadata_batch_return = 0;
    std::vector<std::string>                   metadata_paths;
    std::vector<MetadataBatchCall>             metadata_batch_calls;

    // Delete
    bool                                               batch = false;
    int                                                delete_return = 0;
    bool                                               delete_invoke = true;
    bool                                               delete_defer = false;
    PrinterFileDeleteFn                                pending_delete;
    std::map<std::string, int>                         delete_results;
    int                                                delete_batch_return = 0;
    bool                                               delete_batch_dispatch_fail = false;
    bool                                               delete_batch_defer = false;
    PrinterFileDeleteBatchFn                           pending_delete_batch;
    std::vector<std::string>                           delete_batch_failed;
    std::vector<PrinterFileDeleteOutcome>              delete_batch_scripted;
    std::vector<std::pair<PrinterFileRoot, std::string>> deleted;
    std::vector<DeleteCall>                            delete_calls;
    std::vector<DeleteBatchCall>                       delete_batches;

    // Storage mutations
    std::vector<ChangeCall> changes;
    PrinterFileChange       mutation_change;
    bool                    mutation_invoke = true;
    int                     mutation_return = 0;

    PrinterStorageActions   actions;

    PrinterFileCapabilities file_capabilities(const std::string&) const override
    {
        return capabilities;
    }

    PrinterStorageActions storage_actions(const std::string&) const override
    {
        return actions;
    }

    PrinterFileConnectionInfo printer_file_connection_info(const std::string&) const override
    {
        return current_connection_info;
    }

    void prepare_printer_file_connection(const std::string& dev_id, bool enabled, PrinterFileConnectionInfoFn done,
                                         PrinterFileConnectionErrorFn on_failure) override
    {
        prepare_calls.emplace_back(dev_id, enabled);
        pending_prepare_done    = done;
        pending_prepare_failure = on_failure;
        if (!prepare_invoke)
            return;
        if (!prepare_failure.empty()) {
            if (on_failure)
                on_failure(prepare_failure);
            return;
        }
        if (done)
            done(prepare_info);
    }

    PrinterFileRetry retry_printer_file_connection(const std::string& dev_id) override
    {
        ++retry_calls;
        if (retry_uses_default)
            return Base::retry_printer_file_connection(dev_id);
        if (retry_invokes && pending_prepare_done)
            pending_prepare_done(retry_info);
        return retry_result;
    }

    void reset_printer_file_connection(const std::string& dev_id) override
    {
        ++reset_calls;
        last_reset_dev = dev_id;
        pending_prepare_done    = {};
        pending_prepare_failure = {};
        current_connection_info = {};
    }

    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) override
    {
        return list_printer_files(dev_id, root, std::string(), path, offset, std::move(callback));
    }

    int list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                           const std::string& path, std::size_t offset, PrinterFileListFn callback) override
    {
        last_dev_id = dev_id;
        if (refuse)
            return list_error;
        listed.emplace_back(root, path);
        list_storages.push_back(storage);
        offsets.push_back(offset);
        if (auto root_error = root_list_errors.find(root); root_error != root_list_errors.end()) {
            callback(root_error->second, {}, false);
            return list_return;
        }
        if (list_defer) {
            pending_list = std::move(callback);
            return list_return;
        }
        const std::vector<PrinterFileEntry>& all = entries(root, path);
        if (offset >= fail_from) {
            callback(list_error, {}, false);
            return list_return;
        }
        if (page == 0) {
            callback(0, all, truncated);
            return list_return;
        }
        std::size_t from = ignore_offset ? 0 : std::min(offset, all.size());
        if (overlap != 0 && from > 0)
            from = from > overlap ? from - overlap : 0;
        const std::size_t to = std::min(from + page, all.size());
        using Difference     = std::vector<PrinterFileEntry>::difference_type;
        callback(0, std::vector<PrinterFileEntry>(all.begin() + static_cast<Difference>(from), all.begin() + static_cast<Difference>(to)),
                 to < all.size());
        return list_return;
    }

    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) override
    {
        return get_printer_file_thumbnail(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path},
                                          std::string(), std::move(callback));
    }

    int get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                                   const std::string& thumbnail, PrinterFileThumbnailFn callback) override
    {
        last_dev_id = dev_id;
        picture_roots.push_back(root);
        picture_paths.push_back(file.value);
        thumbnail_calls.push_back(ThumbnailCall{root, file, thumbnail});
        int result = 0;
        auto result_it = picture_results.find(file.value);
        if (result_it == picture_results.end() && !thumbnail.empty())
            result_it = picture_results.find(thumbnail);
        if (result_it != picture_results.end())
            result = result_it->second;
        std::string image;
        if (result == 0) {
            auto image_it = pictures.find(file.value);
            if (image_it == pictures.end() && !thumbnail.empty())
                image_it = pictures.find(thumbnail);
            if (image_it != pictures.end())
                image = image_it->second;
        }
        if (thumbnail_defer) {
            pending_thumbnail = std::move(callback);
            return thumbnail_return;
        }
        if (thumbnail_invoke)
            callback(result, std::move(image));
        return thumbnail_return;
    }

    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) override
    {
        return read_printer_file(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path}, size,
                                 std::move(chunk), std::move(done));
    }

    int read_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                          std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done) override
    {
        last_dev_id = dev_id;
        read_sizes.push_back(size);
        reads.emplace_back(root, file.value);
        read_calls.push_back(ReadCall{root, file});
        const std::string& path = file.value;
        if (read_defer) {
            pending_chunk = std::move(chunk);
            pending_done  = std::move(done);
            return read_return;
        }
        if (!read_invoke)
            return read_return;
        const auto it = contents.find(path);
        const std::string empty;
        const std::string& bytes = it == contents.end() ? empty : it->second;
        for (std::uint64_t offset = 0; offset < static_cast<std::uint64_t>(bytes.size()); offset += range) {
            const std::uint64_t remaining = static_cast<std::uint64_t>(bytes.size()) - offset;
            const std::size_t   count     = static_cast<std::size_t>(std::min<std::uint64_t>(range, remaining));
            if (count == 0)
                break;
            if (!chunk(offset, bytes.substr(static_cast<std::size_t>(offset), count))) {
                done(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
                return read_return;
            }
        }
        int result = 0;
        if (const auto r = read_done_results.find(path); r != read_done_results.end())
            result = r->second;
        done(result);
        return read_return;
    }

    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                            PrinterFileDeleteFn callback) override
    {
        return delete_printer_file(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path},
                                   std::move(callback));
    }

    int delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const PrinterFileIdentifier& file,
                            PrinterFileDeleteFn callback) override
    {
        last_dev_id = dev_id;
        deleted.emplace_back(root, file.value);
        delete_calls.push_back(DeleteCall{root, file});
        if (delete_defer) {
            pending_delete = std::move(callback);
            return delete_return;
        }
        if (!delete_invoke)
            return delete_return;
        int result = 0;
        if (const auto it = delete_results.find(file.value); it != delete_results.end())
            result = it->second;
        if (callback)
            callback(result);
        return delete_return;
    }

    bool supports_files_batch(const std::string&) const override { return batch; }

    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                             PrinterFileDeleteBatchFn callback) override
    {
        std::vector<PrinterFileIdentifier> files;
        files.reserve(paths.size());
        for (const std::string& path : paths)
            files.push_back(PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path});
        return delete_printer_files(dev_id, root, files, std::move(callback));
    }

    int delete_printer_files(const std::string& dev_id, PrinterFileRoot root,
                             const std::vector<PrinterFileIdentifier>& files,
                             PrinterFileDeleteBatchFn callback) override
    {
        last_dev_id = dev_id;
        DeleteBatchCall call;
        call.root  = root;
        call.kind  = files.empty() ? PrinterFileIdentifierKind::Path : files.front().kind;
        call.files = files;
        for (const PrinterFileIdentifier& file : files)
            call.paths.push_back(file.value);
        delete_batches.push_back(std::move(call));
        if (delete_batch_dispatch_fail)
            return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        if (delete_batch_defer) {
            pending_delete_batch = std::move(callback);
            return delete_batch_return;
        }
        PrinterFileDeleteOutcome outcome;
        if (delete_batches.size() <= delete_batch_scripted.size()) {
            outcome = delete_batch_scripted[delete_batches.size() - 1];
        } else {
            outcome.answered = true;
            outcome.result   = 0;
            for (const PrinterFileIdentifier& file : files)
                if (std::find(delete_batch_failed.begin(), delete_batch_failed.end(), file.value) != delete_batch_failed.end())
                    outcome.failed.push_back(file.value);
            if (!outcome.failed.empty()) {
                outcome.result = -1;
                outcome.reason = "refused";
            }
        }
        if (callback)
            callback(outcome);
        return delete_batch_return;
    }

    int fetch_printer_model_archive(PrinterModelArchiveRequest request, PrinterFileCancelledFn cancelled,
                                    PrinterFileModelArchiveFn callback) override
    {
        last_dev_id = request.dev_id;
        archive_requests.push_back(request);
        pending_cancelled = cancelled;
        if (!archive_supported)
            return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        if (!archive_invoke) {
            pending_archive = std::move(callback);
            return archive_return;
        }
        if (callback)
            callback(archive_result, archive_bytes);
        return archive_return;
    }

    int get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                  PrinterFileMetadataFn callback) override
    {
        last_dev_id = dev_id;
        metadata_paths.push_back(path);
        int result = 0;
        if (const auto it = metadata_result_by_path.find(path); it != metadata_result_by_path.end())
            result = it->second;
        if (metadata_invoke)
            callback(result, metadata_for(path));
        else
            pending_metadata = std::move(callback);
        return metadata_return;
    }

    int get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                        PrinterFileMetadataBatchFn callback) override
    {
        last_dev_id = dev_id;
        metadata_batch_calls.push_back(MetadataBatchCall{dev_id, root, paths});
        PrinterFileMetadataBatch outcome;
        for (const std::string& path : paths) {
            if (metadata_defer_once.erase(path) != 0) {
                outcome.deferred.push_back(path);
                continue;
            }
            const bool deferred = metadata_batch_defer_all ||
                                  std::find(metadata_batch_deferred.begin(), metadata_batch_deferred.end(), path) !=
                                      metadata_batch_deferred.end();
            if (deferred) {
                outcome.deferred.push_back(path);
                continue;
            }
            PrinterFileMetadataEntry entry;
            entry.path = path;
            if (const auto it = metadata_result_by_path.find(path); it != metadata_result_by_path.end())
                entry.result = it->second;
            if (entry.result != 0)
                entry.reason = "refused";
            entry.meta = metadata_for(path);
            outcome.results.push_back(std::move(entry));
        }
        for (const PrinterFileMetadataEntry& extra : metadata_batch_extra_results)
            outcome.results.push_back(extra);
        if (metadata_batch_invoke)
            callback(outcome);
        return metadata_batch_return;
    }

    int move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                          PrinterFileChangeFn callback) override
    {
        return record_change("move", dev_id, path, to, std::move(callback));
    }

    int make_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override
    {
        return record_change("mkdir", dev_id, path, {}, std::move(callback));
    }

    int remove_printer_directory(const std::string& dev_id, const std::string& path, PrinterFileChangeFn callback) override
    {
        return record_change("rmdir", dev_id, path, {}, std::move(callback));
    }

private:
    int record_change(std::string kind, std::string const &dev_id, std::string const &path, std::string const &to,
                      PrinterFileChangeFn callback)
    {
        changes.push_back(ChangeCall{std::move(kind), dev_id, path, to});
        if (mutation_invoke && callback)
            callback(mutation_change);
        return mutation_return;
    }

    const std::vector<PrinterFileEntry>& entries(PrinterFileRoot root, const std::string& path) const
    {
        if (root == PrinterFileRoot::Timelapse)
            return timelapse;
        if (path.empty())
            return gcodes;
        const auto it = folders.find(path);
        if (it != folders.end())
            return it->second;
        static const std::vector<PrinterFileEntry> empty;
        return empty;
    }

    PrinterFileMetadata metadata_for(const std::string& path) const
    {
        const auto it = metadata_by_path.find(path);
        return it == metadata_by_path.end() ? meta : it->second;
    }
};

using FakeOperations = FakeFileOperations<IPrinterFileOperations>;

void pump_events()
{
    for (int i = 0; i < 100 && wxTheApp != nullptr; ++i) {
        if (!wxTheApp->HasPendingEvents())
            break;
        wxTheApp->ProcessPendingEvents();
    }
}

bool wait_until(std::function<bool()> const &done, int attempts = 150)
{
    for (int i = 0; i < attempts; ++i) {
        pump_events();
        if (wxTheApp != nullptr)
            wxTheApp->Yield(true);
        pump_events();
        if (done())
            return true;
        wxMilliSleep(2);
    }
    return done();
}

struct WxScope
{
    std::unique_ptr<wxInitializer> init;
    bool                           ok = false;

    WxScope()
    {
#if defined(__linux__)
        if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
            SKIP("This test needs a display (for example, xvfb-run).");
#endif
        if (wxTheApp == nullptr)
            wxApp::SetInstance(new wxApp);
        init = std::make_unique<wxInitializer>();
        ok   = init->IsOk();
        if (ok)
            wxInitAllImageHandlers();
    }
};

struct NoteCall
{
    std::string command;
    int         result = 0;
    std::string reason;
};

struct ResourceImages
{
    std::string previous = var_dir();

    ResourceImages()
    {
        set_var_dir((boost::filesystem::path(PROFILES_DIR).parent_path() / "images").string());
    }
    ~ResourceImages() { set_var_dir(previous); }

    ResourceImages(const ResourceImages&)            = delete;
    ResourceImages& operator=(const ResourceImages&) = delete;
};

struct PrinterFileSystemFixture
{
    ResourceImages                      images;
    WxScope                             gui;
    std::shared_ptr<FakeOperations>       agent = std::make_shared<FakeOperations>();
    bool                                device_ready = true;
    std::set<std::string>               rejected_commands;
    std::vector<NoteCall>               note_calls;
    std::vector<std::pair<std::string, std::string>> refused_calls;
    bool                                hide_unsupported = false;
    boost::shared_ptr<PrinterFileSystem> fs;

    PrinterFileSystemFixture()
    {
        if (!gui.ok)
            SKIP("wxWidgets could not initialize");
        agent->gcodes    = {entry("Cube.gcode", 1000, 1700000000), entry("Vase.gcode.3mf", 2000, 1700000100),
                            entry("notes.txt", 10, 1)};
        agent->timelapse = {entry("video_1.mp4", 10, 1700000200)};
        agent->capabilities.list         = true;
        agent->capabilities.thumbnail    = true;
        agent->capabilities.read         = true;
        agent->capabilities.remove       = true;
        agent->capabilities.metadata     = true;
        agent->capabilities.read_project = true;
        agent->capabilities.directories  = true;
        agent->capabilities.move         = true;
        agent->capabilities.mkdir        = true;
        agent->capabilities.rmdir        = true;
        agent->mutation_change.answered  = true;
        agent->mutation_change.result    = 0;
        fs = boost::make_shared<PrinterFileSystem>();
        fs->Attach("printer-1", agent, [this] { return device_context(); });
    }

    ~PrinterFileSystemFixture()
    {
        if (agent)
            agent->clear_deferred();
    }

    PrinterFileSystem::DeviceContext device_context()
    {
        PrinterFileSystem::DeviceContext context;
        context.ready = device_ready;
        context.offers_command = [this](const std::string& command) {
            return rejected_commands.count(command) == 0;
        };
        context.note_unsupported = [this](const std::string& command, int result, const std::string& reason) {
            note_calls.push_back(NoteCall{command, result, reason});
            if (hide_unsupported) {
                rejected_commands.insert(command);
                return true;
            }
            return false;
        };
        context.notify_refused = [this](const std::string& command, const std::string& reason) {
            refused_calls.emplace_back(command, reason);
        };
        return context;
    }

    void connect()
    {
        fs->Start();
        pump_events();
    }

    void list(PrinterFileSystem::FileType type, std::string const &storage = {})
    {
        fs->SetFileType(type, storage);
        fs->ListAllFiles();
        pump_events();
    }
};

} // namespace

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system attaches and starts a ready device", "[PrinterFileSystem]")
{
    CHECK(fs->IsAttached());
    CHECK(fs->GetDeviceId() == "printer-1");
    connect();
    REQUIRE(agent->prepare_calls.size() == 1);
    CHECK(agent->prepare_calls[0].first == "printer-1");
    CHECK(agent->prepare_calls[0].second);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system waits for a ready device and retries when it becomes ready", "[PrinterFileSystem]")
{
    device_ready = false;
    connect();
    REQUIRE(agent->prepare_calls.size() == 1);
    CHECK_FALSE(agent->prepare_calls[0].second);
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK_FALSE(fs->GetStorageCapabilities().ready);
    CHECK_FALSE(fs->connection_status().empty());

    device_ready = true;
    fs->UpdateDeviceState();
    pump_events();
    REQUIRE(agent->prepare_calls.size() == 2);
    CHECK(agent->prepare_calls[1].second);
    CHECK(fs->GetStorageCapabilities().ready);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    CHECK(fs->connection_status().empty());
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system retries a waiting connection through the operations implementation", "[PrinterFileSystem]")
{
    const bool wait_enable = GENERATE(false, true);
    CAPTURE(wait_enable);
    const std::string status_text = wait_enable ? "enable file access" : "wait for support";
    agent->prepare_info.waiting_enable  = wait_enable;
    agent->prepare_info.waiting_support = !wait_enable;
    agent->prepare_info.status          = status_text;
    agent->retry_invokes                = true;
    connect();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(fs->waiting_enable() == wait_enable);
    CHECK(fs->waiting_support() == !wait_enable);
    CHECK(fs->connection_status() == status_text);

    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 1);
    CHECK(agent->prepare_calls.size() == 1);
    CHECK_FALSE(fs->waiting_enable());
    CHECK_FALSE(fs->waiting_support());
    CHECK(fs->connection_status().empty());
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports an asynchronous preparation failure and retries it", "[PrinterFileSystem]")
{
    agent->prepare_invoke = false;
    connect();
    CHECK(fs->GetStatus() == PrinterFileSystem::Initializing);
    REQUIRE(agent->pending_prepare_failure);
    agent->pending_prepare_failure("blocked by printer");
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(fs->connection_status() == "blocked by printer");
    CHECK_FALSE(fs->waiting_enable());
    CHECK_FALSE(fs->waiting_support());
    CHECK(fs->GetLastError() == 0);

    agent->retry_invokes = true;
    agent->retry_info    = {};
    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 1);
    CHECK(fs->connection_status().empty());
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A failed enabled preparation stays retry-pending and retries on the device update", "[PrinterFileSystem]")
{
    agent->prepare_invoke = false;
    connect();
    REQUIRE(agent->pending_prepare_failure);
    agent->pending_prepare_failure("blocked by printer");
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);

    agent->retry_invokes = true;
    agent->retry_info    = {};
    fs->UpdateDeviceState();
    pump_events();
    CHECK(agent->retry_calls == 1);
    CHECK(agent->prepare_calls.size() == 1);
    CHECK(fs->connection_status().empty());
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A preparation failure before the device is ready is prepared again", "[PrinterFileSystem]")
{
    device_ready          = false;
    agent->prepare_invoke = false;
    connect();
    REQUIRE(agent->pending_prepare_failure);
    agent->pending_prepare_failure("printer offline");
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK_FALSE(fs->GetStorageCapabilities().ready);

    agent->retry_invokes  = true;
    agent->prepare_invoke = true;
    device_ready          = true;
    fs->UpdateDeviceState();
    pump_events();
    CHECK(agent->retry_calls == 0);
    REQUIRE(agent->prepare_calls.size() == 2);
    CHECK(agent->prepare_calls[1].second);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system clears connection state when detached", "[PrinterFileSystem]")
{
    agent->prepare_invoke = false;
    connect();
    PrinterFileConnectionInfoFn stale_done = agent->pending_prepare_done;
    REQUIRE(stale_done);
    fs->Detach();
    CHECK_FALSE(fs->IsAttached());
    CHECK(fs->GetDeviceId().empty());
    CHECK(agent->reset_calls == 1);
    CHECK(agent->last_reset_dev == "printer-1");
    CHECK(fs->GetStatus() == PrinterFileSystem::Reconnecting);
    CHECK(fs->GetCount() == 0);
    CHECK(fs->connection_status().empty());
    stale_done(PrinterFileConnectionInfo{});
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Reconnecting);
    CHECK_FALSE(fs->waiting_enable());
    CHECK_FALSE(fs->waiting_support());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system ignores a listing reply that arrives after detach", "[PrinterFileSystem]")
{
    connect();
    agent->list_defer = true;
    fs->SetFileType(PrinterFileSystem::F_MODEL);
    fs->ListAllFiles();
    REQUIRE(agent->pending_list);
    PrinterFileListFn late = agent->take_list_callback();
    fs->Detach();
    late(0, {entry("Late.gcode", 1, 1)}, false);
    pump_events();
    CHECK(fs->GetCount() == 0);
    CHECK(fs->GetLastError() == 0);
    CHECK_FALSE(fs->IsAttached());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system recovers a same-device reconnect with pending requests", "[PrinterFileSystem]")
{
    auto reconnect = [this]() {
        fs->Detach();
        agent->clear_deferred();
        auto replacement = boost::make_shared<PrinterFileSystem>();
        replacement->Attach("printer-1", agent, [this] { return device_context(); });
        fs = replacement;
        agent->list_defer   = false;
        agent->delete_defer = false;
        fs->SetFileType(PrinterFileSystem::F_MODEL);
        fs->Start();
        pump_events();
        fs->ListAllFiles();
        pump_events();
    };

    SECTION("a pending listing is discarded and the fresh filesystem lists")
    {
        connect();
        agent->list_defer = true;
        fs->SetFileType(PrinterFileSystem::F_MODEL);
        fs->ListAllFiles();
        pump_events();
        REQUIRE(agent->pending_list);

        reconnect();
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 2);
        CHECK(agent->prepare_calls.size() == 2);
    }

    SECTION("a pending deletion is discarded and the fresh filesystem deletes")
    {
        connect();
        list(PrinterFileSystem::F_MODEL);
        agent->delete_defer = true;
        fs->DeleteFiles(0);
        pump_events();
        REQUIRE(agent->pending_delete);

        reconnect();
        agent->deleted.clear();
        REQUIRE(fs->GetCount() == 2);
        fs->DeleteFiles(0);
        pump_events();
        CHECK(agent->deleted.size() == 1);
        CHECK(fs->GetCount() == 1);
        CHECK(fs->GetFile(0).name == "Cube.gcode");
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system lists model and timelapse files by root and filters entries", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 1000, 1700000000), entry("Vase.gcode.3mf", 2000, 1700000100),
                     entry("notes.txt", 10, 1), entry("Model.GCODE", 5, 3), entry("Project.3MF", 6, 4)};
    agent->timelapse = {entry("video_1.mp4", 10, 1700000200), folder("thumbs")};
    connect();
    list(PrinterFileSystem::F_MODEL);
    REQUIRE(fs->GetCount() == 4);
    CHECK(fs->GetFile(0).name == "Vase.gcode.3mf");
    CHECK(fs->GetFile(0).path == "Vase.gcode.3mf");
    CHECK(fs->GetFile(0).size == 2000);
    CHECK(fs->GetFile(0).time == 1700000100);
    CHECK_FALSE(fs->GetFile(0).is_dir);
    CHECK(fs->GetFile(1).name == "Cube.gcode");
    CHECK(fs->GetFile(2).name == "Project.3MF");
    CHECK(fs->GetFile(3).name == "Model.GCODE");
    CHECK(fs->GetFile(3).path == "Model.GCODE");
    CHECK(agent->listed == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::GCodes, ""}});
    CHECK(agent->last_dev_id == "printer-1");

    list(PrinterFileSystem::F_TIMELAPSE);
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "video_1.mp4");
    CHECK(fs->GetFile(0).path == "video_1.mp4");
    CHECK(agent->listed.back() == std::make_pair(PrinterFileRoot::Timelapse, std::string()));

    const std::size_t calls_before_video = agent->listed.size();
    list(PrinterFileSystem::F_VIDEO);
    CHECK(fs->GetCount() == 0);
    CHECK(agent->listed.size() == calls_before_video);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system orders folders before files and enters model directories", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 1000, 1700000000), entry("Vase.gcode.3mf", 2000, 1700000100), folder("archive")};
    agent->folders["archive"] = {folder("archive/2026"), entry("archive/Old.gcode", 30, 1690000100),
                                 entry("archive/notes.txt", 1, 1)};
    agent->timelapse = {folder("thumbs"), entry("video_1.mp4", 10, 1700000200), entry("clip.mp4", 20, 1690000200)};
    connect();
    list(PrinterFileSystem::F_MODEL);
    REQUIRE(fs->GetCount() == 3);
    CHECK(fs->GetFile(0).name == "archive");
    CHECK(fs->GetFile(0).is_dir);
    CHECK_FALSE(fs->GetFile(1).is_dir);
    CHECK(fs->GetFile(1).name == "Vase.gcode.3mf");
    CHECK(fs->GetFile(2).name == "Cube.gcode");

    fs->EnterDirectory("archive");
    CHECK(fs->GetDirectory() == "archive");
    fs->ListAllFiles();
    pump_events();
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).name == "2026");
    CHECK(fs->GetFile(0).path == "archive/2026");
    CHECK(fs->GetFile(0).is_dir);
    CHECK(fs->GetFile(1).name == "Old.gcode");
    CHECK(fs->GetFile(1).path == "archive/Old.gcode");
    CHECK(agent->listed.back() == std::make_pair(PrinterFileRoot::GCodes, std::string("archive")));

    list(PrinterFileSystem::F_TIMELAPSE);
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).name == "video_1.mp4");
    CHECK(fs->GetFile(1).name == "clip.mp4");
    CHECK(agent->listed.back() == std::make_pair(PrinterFileRoot::Timelapse, std::string()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system follows paged listings", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("E.gcode", 1, 5), entry("D.gcode", 1, 4), entry("C.gcode", 1, 3), entry("B.gcode", 1, 2),
                     entry("A.gcode", 1, 1)};
    agent->page   = 2;
    connect();
    list(PrinterFileSystem::F_MODEL);
    CHECK(agent->offsets == std::vector<std::size_t>{0, 2, 4});
    REQUIRE(fs->GetCount() == 5);
    CHECK(fs->GetFile(0).name == "E.gcode");
    CHECK(fs->GetFile(1).name == "D.gcode");
    CHECK(fs->GetFile(2).name == "C.gcode");
    CHECK(fs->GetFile(3).name == "B.gcode");
    CHECK(fs->GetFile(4).name == "A.gcode");
    CHECK_FALSE(fs->IsListTruncated());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system handles repeated, failing, and oversized listing pages", "[PrinterFileSystem]")
{
    SECTION("repeated pages stop when nothing new arrives")
    {
        agent->gcodes = {entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
        agent->page   = 2;
        agent->ignore_offset = true;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(agent->offsets == std::vector<std::size_t>{0, 2});
        REQUIRE(fs->GetCount() == 2);
        CHECK(fs->GetFile(0).name == "C.gcode");
        CHECK(fs->GetFile(1).name == "B.gcode");
        CHECK(fs->IsListTruncated());
    }

    SECTION("overlapping pages are deduplicated")
    {
        agent->gcodes = {entry("A.gcode", 1, 4), entry("B.gcode", 1, 3), entry("C.gcode", 1, 2), entry("D.gcode", 1, 1)};
        agent->page    = 2;
        agent->overlap = 1;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(agent->offsets == std::vector<std::size_t>{0, 2, 4});
        REQUIRE(fs->GetCount() == 4);
        CHECK(fs->GetFile(0).name == "A.gcode");
        CHECK(fs->GetFile(1).name == "B.gcode");
        CHECK(fs->GetFile(2).name == "C.gcode");
        CHECK(fs->GetFile(3).name == "D.gcode");
        CHECK_FALSE(fs->IsListTruncated());
    }

    SECTION("a later page failure keeps earlier pages and marks truncation")
    {
        agent->gcodes    = {entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
        agent->page      = 2;
        agent->fail_from = 2;
        connect();
        list(PrinterFileSystem::F_MODEL);
        REQUIRE(fs->GetCount() == 2);
        CHECK(fs->GetFile(0).name == "C.gcode");
        CHECK(fs->GetFile(1).name == "B.gcode");
        CHECK(fs->IsListTruncated());
        CHECK(fs->GetLastError() == 0);
    }

    SECTION("a first page connection failure fails the listing")
    {
        agent->gcodes     = {entry("A.gcode", 1, 1)};
        agent->fail_from  = 0;
        agent->list_error = NetworkErrConnectionToServerFailed;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetCount() == 0);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
        CHECK(fs->GetLastError() == PrinterFileSystem::ERROR_PIPE);
        CHECK_FALSE(fs->IsListTruncated());
    }

    SECTION("a listing past the read cap is cut short")
    {
        agent->gcodes.clear();
        for (int i = 0; i < 6000; ++i)
            agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 6000 - i));
        agent->page = 1000;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(agent->offsets == std::vector<std::size_t>{0, 1000, 2000, 3000, 4000});
        CHECK(fs->GetCount() == 5000);
        CHECK(fs->IsListTruncated());
    }

    SECTION("a non-divisible page never exceeds the read cap and keeps the raw offset")
    {
        agent->gcodes.clear();
        for (int i = 0; i < 6000; ++i)
            agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 6000 - i));
        agent->page = 3000;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(agent->offsets == std::vector<std::size_t>{0, 3000});
        CHECK(fs->GetCount() == 5000);
        CHECK(fs->IsListTruncated());
    }

    SECTION("an oversized single page is capped and marked truncated")
    {
        agent->gcodes.clear();
        for (int i = 0; i < 6000; ++i)
            agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 6000 - i));
        agent->page      = 0;
        agent->truncated = false;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(agent->offsets == std::vector<std::size_t>{0});
        CHECK(fs->GetCount() == 5000);
        CHECK(fs->IsListTruncated());
    }

    SECTION("a synchronous callback followed by a nonzero return succeeds once")
    {
        agent->list_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetCount() == 2);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
    }

    SECTION("an empty entry path fails a model listing")
    {
        PrinterFileEntry bad;
        bad.name   = "folder";
        bad.is_dir = true;
        agent->gcodes = {bad};
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetCount() == 0);
        CHECK(fs->GetLastError() == PrinterFileSystem::FILE_TYPE_ERR);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports an unsupported agent listing", "[PrinterFileSystem]")
{
    agent->refuse = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCount() == 0);
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(fs->GetLastError() == PrinterFileSystem::FILE_TYPE_ERR);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system maps listing failures and only reconnects on connection loss", "[PrinterFileSystem]")
{
    connect();
    SECTION("a missing timelapse root leaves the model listing usable without refresh")
    {
        agent->root_list_errors[PrinterFileRoot::Timelapse] = NetworkErrFileNotExist;
        list(PrinterFileSystem::F_TIMELAPSE);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
        CHECK(fs->GetLastError() == PrinterFileSystem::FILE_NO_EXIST);
        CHECK(agent->prepare_calls.size() == 1);
        CHECK(agent->retry_calls == 0);

        agent->root_list_errors.clear();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 2);
        CHECK(agent->prepare_calls.size() == 1);
        CHECK(agent->retry_calls == 0);
    }

    SECTION("listing failures map to their cause")
    {
        const std::vector<std::pair<int, int>> cases = {
            {NetworkErrFileNotExist, PrinterFileSystem::FILE_NO_EXIST},
            {ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, PrinterFileSystem::FILE_TYPE_ERR},
            {ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE, PrinterFileSystem::FILE_TYPE_ERR},
            {NetworkErrInvalidResult, PrinterFileSystem::ERROR_JSON},
            {NetworkErrCanceled, PrinterFileSystem::ERROR_CANCEL},
            {ORCA_NETWORK_ERR_REQUEST_FAILED, PrinterFileSystem::ERROR_LIST},
            {NetworkErrTimeout, PrinterFileSystem::ERROR_LIST},
        };
        for (auto const &[code, expected] : cases) {
            CAPTURE(code);
            agent->root_list_errors[PrinterFileRoot::GCodes] = code;
            list(PrinterFileSystem::F_MODEL);
            CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
            CHECK(fs->GetLastError() == expected);
            CAPTURE(expected);
            CHECK(agent->prepare_calls.size() == 1);
            CHECK(agent->retry_calls == 0);
        }
        agent->root_list_errors.clear();
    }

    SECTION("an actual transport loss marks the connection failed and reconnects")
    {
        agent->refuse     = true;
        agent->list_error = NetworkErrConnectionToServerFailed;
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
        CHECK(fs->GetLastError() == PrinterFileSystem::ERROR_PIPE);

        agent->refuse        = false;
        agent->retry_invokes = true;
        agent->retry_info    = {};
        fs->Retry();
        pump_events();
        CHECK(agent->retry_calls == 1);
        CHECK(agent->prepare_calls.size() == 1);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 2);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system treats a snapshot truncated reply as incomplete", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
    agent->page   = 1;
    agent->truncated = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    CHECK(agent->offsets == std::vector<std::size_t>{0, 1});
    CHECK(fs->GetCount() == 2);
    CHECK_FALSE(fs->IsListTruncated());

    agent->offsets.clear();
    agent->capabilities.list_is_snapshot = true;
    fs->UpdateDeviceState();
    fs->ListAllFiles();
    pump_events();
    CHECK(agent->offsets == std::vector<std::size_t>{0});
    CHECK(fs->GetCount() == 1);
    CHECK(fs->IsListTruncated());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system retries and refreshes after a failed listing", "[PrinterFileSystem]")
{
    SECTION("a dropped connection retries preparation and relists")
    {
        agent->refuse     = true;
        agent->list_error = NetworkErrConnectionToServerFailed;
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
        CHECK(fs->GetLastError() == PrinterFileSystem::ERROR_PIPE);

        agent->refuse        = false;
        agent->retry_invokes = true;
        agent->retry_info    = {};
        fs->Retry();
        pump_events();
        CHECK(agent->retry_calls == 1);
        CHECK(agent->prepare_calls.size() == 1);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 2);
    }

    SECTION("a live connection refreshes on retry")
    {
        PrinterFileEntry bad;
        bad.name   = "folder";
        bad.is_dir = true;
        agent->gcodes = {bad};
        connect();
        list(PrinterFileSystem::F_MODEL);
        CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
        CHECK(fs->GetLastError() == PrinterFileSystem::FILE_TYPE_ERR);

        agent->gcodes = {entry("Cube.gcode", 1000, 1)};
        fs->Retry();
        pump_events();
        CHECK(agent->retry_calls == 0);
        CHECK(agent->prepare_calls.size() == 1);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 1);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system prepares again when retry is not handled", "[PrinterFileSystem]")
{
    agent->refuse             = true;
    agent->list_error         = NetworkErrConnectionToServerFailed;
    agent->retry_uses_default = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(fs->GetLastError() == PrinterFileSystem::ERROR_PIPE);

    agent->refuse = false;
    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 1);
    REQUIRE(agent->prepare_calls.size() == 2);
    CHECK(agent->prepare_calls[1].second);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
    CHECK(fs->GetLastError() == 0);
    CHECK(fs->GetCount() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Polling a waiting preparation does not retry it until asked", "[PrinterFileSystem]")
{
    agent->prepare_info.waiting_enable = true;
    agent->prepare_info.status         = "enable file access";
    agent->retry_invokes               = true;
    connect();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(agent->prepare_calls.size() == 1);
    CHECK(agent->retry_calls == 0);

    for (int i = 0; i < 3; ++i) {
        fs->UpdateDeviceState();
        pump_events();
    }
    CHECK(agent->retry_calls == 0);
    CHECK(agent->prepare_calls.size() == 1);
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);

    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 1);
    CHECK(fs->connection_status().empty());
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "An in-flight preparation is not re-driven by polling or retry", "[PrinterFileSystem]")
{
    agent->prepare_invoke = false;
    connect();
    CHECK(fs->GetStatus() == PrinterFileSystem::Initializing);
    REQUIRE(agent->prepare_calls.size() == 1);

    for (int i = 0; i < 3; ++i) {
        fs->UpdateDeviceState();
        pump_events();
    }
    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 0);
    CHECK(agent->prepare_calls.size() == 1);
    CHECK(fs->GetStatus() == PrinterFileSystem::Initializing);

    REQUIRE(agent->pending_prepare_done);
    agent->pending_prepare_done(PrinterFileConnectionInfo{});
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A failed preparation retries once on polling and then waits for explicit retry", "[PrinterFileSystem]")
{
    agent->prepare_invoke = false;
    connect();
    REQUIRE(agent->pending_prepare_failure);
    agent->pending_prepare_failure("first failure");
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(agent->retry_calls == 0);

    fs->UpdateDeviceState();
    pump_events();
    CHECK(agent->retry_calls == 1);
    CHECK(agent->prepare_calls.size() == 1);

    for (int i = 0; i < 3; ++i) {
        fs->UpdateDeviceState();
        pump_events();
    }
    CHECK(agent->retry_calls == 1);
    CHECK(agent->prepare_calls.size() == 1);

    agent->pending_prepare_failure("second failure");
    pump_events();
    CHECK(fs->GetStatus() == PrinterFileSystem::Failed);
    CHECK(fs->connection_status() == "second failure");
    for (int i = 0; i < 3; ++i) {
        fs->UpdateDeviceState();
        pump_events();
    }
    CHECK(agent->retry_calls == 1);
    CHECK(agent->prepare_calls.size() == 1);

    agent->retry_invokes = true;
    agent->retry_info    = {};
    fs->Retry();
    pump_events();
    CHECK(agent->retry_calls == 2);
    CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
    CHECK(fs->connection_status().empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system lists the selected storage across pages", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("E.gcode", 1, 5), entry("D.gcode", 1, 4), entry("C.gcode", 1, 3),
                     entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
    agent->page   = 2;
    connect();
    list(PrinterFileSystem::F_MODEL, "sdcard");
    CHECK(agent->list_storages == std::vector<std::string>{"sdcard", "sdcard", "sdcard"});
    CHECK(agent->offsets == std::vector<std::size_t>{0, 2, 4});
    CHECK(fs->GetCount() == 5);

    list(PrinterFileSystem::F_MODEL, "emmc");
    CHECK(agent->list_storages.size() == 6);
    CHECK(agent->list_storages.back() == "emmc");
    CHECK(fs->GetCount() == 5);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system ignores a stale listing error after a directory or storage switch", "[PrinterFileSystem]")
{
    SECTION("directory switch")
    {
        agent->folders["archive"] = {entry("archive/Old.gcode", 30, 10)};
        connect();
        list(PrinterFileSystem::F_MODEL);

        agent->list_defer = true;
        fs->ListAllFiles();
        REQUIRE(agent->pending_list);
        PrinterFileListFn stale = agent->take_list_callback();
        fs->EnterDirectory("archive");
        CHECK(fs->GetDirectory() == "archive");
        stale(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, false);
        pump_events();
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetStatus() == PrinterFileSystem::ListSyncing);
        CHECK(fs->GetCount() == 0);

        agent->list_defer = false;
        fs->ListAllFiles();
        pump_events();
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetCount() == 1);
    }

    SECTION("storage switch")
    {
        connect();
        list(PrinterFileSystem::F_MODEL, "emmc");
        REQUIRE(fs->GetCount() == 2);

        agent->list_defer = true;
        fs->SetFileType(PrinterFileSystem::F_MODEL, "sdcard");
        fs->ListAllFiles();
        REQUIRE(agent->pending_list);
        PrinterFileListFn stale = agent->take_list_callback();
        fs->SetFileType(PrinterFileSystem::F_MODEL, "emmc");
        stale(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, false);
        pump_events();
        CHECK(fs->GetLastError() == 0);
        CHECK(fs->GetCount() == 2);
        CHECK(fs->GetStatus() != PrinterFileSystem::Failed);

        agent->list_defer = false;
        fs->ListAllFiles();
        pump_events();
        CHECK(fs->GetStatus() == PrinterFileSystem::ListReady);
        CHECK(fs->GetCount() == 2);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system composes capabilities and print options from agent actions and command offers", "[PrinterFileSystem]")
{
    agent->capabilities = PrinterFileCapabilities{true, true, true, true, true, true, true, true, true, true};
    agent->actions.stored_print = StoredPrintMode::StoredPath;
    agent->actions.print_history     = true;
    agent->actions.timelapse_space   = true;
    rejected_commands.insert("files.move");
    rejected_commands.insert("info.get_print_history");
    connect();
    const Slic3r::GUI::PrinterStorageCapabilities& caps = fs->GetStorageCapabilities();
    CHECK(caps.ready);
    CHECK(caps.files.list);
    CHECK(caps.files.thumbnail);
    CHECK(caps.files.read);
    CHECK(caps.files.remove);
    CHECK(caps.files.metadata);
    CHECK(caps.files.read_project);
    CHECK(caps.files.directories);
    CHECK(caps.files.mkdir);
    CHECK(caps.files.rmdir);
    CHECK_FALSE(caps.files.move);
    CHECK(caps.mkdir);
    CHECK(caps.rmdir);
    CHECK_FALSE(caps.move);
    CHECK(caps.stored_print == StoredPrintMode::StoredPath);
    CHECK(caps.model_download);
    CHECK_FALSE(caps.history);
    CHECK(caps.timelapse_space);
    CHECK(fs->GetCapabilities().mkdir);
    CHECK_FALSE(fs->GetCapabilities().move);

    PrinterFileSystem::File printable;
    printable.name = "Cube.gcode";
    CHECK(fs->IsPrintable(printable));
    printable.name = "Project.3mf";
    CHECK_FALSE(fs->IsPrintable(printable));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system keeps legacy model archive print capability separate from model download", "[PrinterFileSystem]")
{
    agent->capabilities.read   = true;
    agent->capabilities.directories = false;
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->actions.allow_all_listed_models = true;
    agent->actions.allow_model_download = false;
    connect();
    const Slic3r::GUI::PrinterStorageCapabilities& caps = fs->GetStorageCapabilities();
    CHECK(caps.stored_print == StoredPrintMode::ModelArchive);
    CHECK_FALSE(caps.model_download);
    CHECK(caps.files.read);
    CHECK_FALSE(caps.files.directories);

    PrinterFileSystem::File printable;
    printable.name = "Project.3mf";
    CHECK(fs->IsPrintable(printable));
    printable.name = "Cube.gcode";
    CHECK(fs->IsPrintable(printable));

    agent->actions.allow_model_download = true;
    fs->UpdateDeviceState();
    CHECK(fs->GetStorageCapabilities().model_download);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system composes no storage actions for an operations-only attachment", "[PrinterFileSystem]")
{
    auto ops = std::make_shared<FakeOperations>();
    ops->capabilities.read = true;
    ops->capabilities.list = true;
    fs->Detach();
    fs->Attach("printer-2", ops, [this] { return device_context(); });
    const Slic3r::GUI::PrinterStorageCapabilities& caps = fs->GetStorageCapabilities();
    CHECK(fs->GetDeviceId() == "printer-2");
    CHECK(caps.ready);
    CHECK(caps.files.list);
    CHECK(caps.files.read);
    CHECK(caps.stored_print == StoredPrintMode::NoPrint);
    CHECK_FALSE(caps.history);
    CHECK_FALSE(caps.timelapse_space);
    CHECK(caps.model_download);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "An explicit filesystem option overrides capability-derived options", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    PrinterFileSystem::FileSystemOptions options;
    options.restrict_printable_names = true;
    fs->SetOptions(options);
    connect();
    PrinterFileSystem::File printable;
    printable.name = "Project.3mf";
    CHECK_FALSE(fs->IsPrintable(printable));
    printable.name = "Cube.gcode";
    CHECK(fs->IsPrintable(printable));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system loads a timelapse thumbnail from its root", "[PrinterFileSystem]")
{
    agent->pictures["video_1.mp4"] = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.thumbnail.IsOk());
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    CHECK(agent->picture_roots == std::vector<PrinterFileRoot>{PrinterFileRoot::Timelapse});
    CHECK(agent->picture_paths == std::vector<std::string>{"video_1.mp4"});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A missing timelapse thumbnail keeps the placeholder", "[PrinterFileSystem]")
{
    const int result = GENERATE(0, ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CAPTURE(result);
    agent->picture_results["video_1.mp4"] = result;
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.thumbnail.IsOk());
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    CHECK(agent->picture_paths == std::vector<std::string>{"video_1.mp4"});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reads model metadata and then fetches its thumbnail", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 1000, 1700000000)};
    agent->batch  = true;
    PrinterFileMetadata meta;
    meta.estimated_time  = 3725;
    meta.filament_weight = 31.6;
    agent->metadata_by_path["Cube.gcode"] = meta;
    agent->pictures["Cube.gcode"]         = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.Metadata("Time", "") == "1h2m");
    CHECK(file.Metadata("Weight", "") == "32g");
    CHECK(file.Metadata("Thumbnail", "").empty());
    CHECK(file.thumbnail.IsOk());
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    CHECK(agent->metadata_paths == std::vector<std::string>{"Cube.gcode"});
    CHECK(agent->metadata_batch_calls.empty());
    CHECK(agent->picture_paths == std::vector<std::string>{"Cube.gcode"});
    CHECK(agent->picture_roots == std::vector<PrinterFileRoot>{PrinterFileRoot::GCodes});
    REQUIRE(agent->thumbnail_calls.size() == 1);
    CHECK(agent->thumbnail_calls[0].file.kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->thumbnail_calls[0].thumbnail.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Metadata title, thumbnail and plate thumbnails reach the file card", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 1000, 10)};
    PrinterFileMetadata meta;
    meta.estimated_time  = 60;
    meta.filament_weight = 1.5;
    meta.title           = "Benchy";
    meta.thumbnail       = "Metadata/plate_1.png";
    meta.plate_thumbnails = {"Metadata/plate_1.png", "", "Metadata/plate_2.png"};
    agent->metadata_by_path["Cube.gcode"] = meta;
    agent->pictures["Metadata/plate_1.png"] = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.Metadata("Title", "") == "Benchy");
    CHECK(file.Metadata("Thumbnail", "") == "Metadata/plate_1.png");
    CHECK(file.Metadata("plate_thumbnail_1", "") == "Metadata/plate_1.png");
    CHECK(file.Metadata("plate_thumbnail_2", "") == "Metadata/plate_2.png");
    CHECK(file.thumbnail.IsOk());
    REQUIRE(agent->thumbnail_calls.size() == 1);
    CHECK(agent->thumbnail_calls[0].file.kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->thumbnail_calls[0].file.value == "Cube.gcode");
    CHECK(agent->thumbnail_calls[0].thumbnail == "Metadata/plate_1.png");
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system batches model metadata and retries deferred files", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("A.gcode", 1, 2), entry("B.gcode", 1, 1)};
    agent->batch  = true;
    PrinterFileMetadata meta_a;
    meta_a.estimated_time  = 60;
    meta_a.filament_weight = 1.5;
    PrinterFileMetadata meta_b;
    meta_b.estimated_time  = 3660;
    meta_b.filament_weight = 2.5;
    agent->metadata_by_path["A.gcode"] = meta_a;
    agent->metadata_by_path["B.gcode"] = meta_b;
    agent->metadata_defer_once.insert("B.gcode");
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 2);
    pump_events();
    REQUIRE(agent->metadata_batch_calls.size() == 2);
    CHECK(agent->metadata_batch_calls[0].dev_id == "printer-1");
    CHECK(agent->metadata_batch_calls[0].root == PrinterFileRoot::GCodes);
    CHECK(agent->metadata_batch_calls[0].paths == std::vector<std::string>{"A.gcode", "B.gcode"});
    CHECK(agent->metadata_batch_calls[1].paths == std::vector<std::string>{"B.gcode"});
    CHECK(agent->metadata_paths.empty());
    const PrinterFileSystem::File& file_a = fs->GetFile(0);
    const PrinterFileSystem::File& file_b = fs->GetFile(1);
    CHECK(file_a.name == "A.gcode");
    CHECK(file_b.name == "B.gcode");
    CHECK(file_a.Metadata("Time", "") == "1m");
    CHECK(file_a.Metadata("Weight", "") == "2g");
    CHECK(file_b.Metadata("Time", "") == "1h1m");
    CHECK(file_b.Metadata("Weight", "") == "3g");
    CHECK(agent->picture_paths == std::vector<std::string>{"A.gcode", "B.gcode"});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system keeps the first duplicate batch metadata result", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("A.gcode", 1, 2), entry("B.gcode", 1, 1)};
    agent->batch  = true;
    PrinterFileMetadata meta_a;
    meta_a.estimated_time  = 60;
    meta_a.filament_weight = 1.5;
    PrinterFileMetadata meta_b;
    meta_b.estimated_time  = 120;
    meta_b.filament_weight = 2.5;
    agent->metadata_by_path["A.gcode"] = meta_a;
    agent->metadata_by_path["B.gcode"] = meta_b;
    PrinterFileMetadataEntry duplicate;
    duplicate.path   = "A.gcode";
    duplicate.result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    duplicate.reason = "second result";
    agent->metadata_batch_extra_results.push_back(duplicate);
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 2);
    pump_events();
    REQUIRE(agent->metadata_batch_calls.size() == 1);
    CHECK(agent->metadata_batch_calls[0].paths == std::vector<std::string>{"A.gcode", "B.gcode"});
    const PrinterFileSystem::File& file_a = fs->GetFile(0);
    const PrinterFileSystem::File& file_b = fs->GetFile(1);
    CHECK(file_a.name == "A.gcode");
    CHECK(file_b.name == "B.gcode");
    CHECK(file_a.Metadata("Time", "") == "1m");
    CHECK(file_a.Metadata("Weight", "") == "2g");
    CHECK(file_b.Metadata("Time", "") == "2m");
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports missing metadata for a failed batch entry", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("A.gcode", 1, 2), entry("B.gcode", 1, 1)};
    agent->batch  = true;
    PrinterFileMetadata meta;
    meta.estimated_time  = 60;
    meta.filament_weight = 1.5;
    agent->metadata_by_path["A.gcode"] = meta;
    agent->metadata_result_by_path["B.gcode"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 2);
    pump_events();
    REQUIRE(agent->metadata_batch_calls.size() == 1);
    const PrinterFileSystem::File& file_a = fs->GetFile(0);
    const PrinterFileSystem::File& file_b = fs->GetFile(1);
    CHECK(file_a.name == "A.gcode");
    CHECK(file_b.name == "B.gcode");
    CHECK(file_a.Metadata("Time", "") == "1m");
    CHECK(file_b.Metadata("Time", "").empty());
    CHECK((file_b.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    CHECK(agent->picture_paths == std::vector<std::string>{"A.gcode", "B.gcode"});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system downloads files in chunks and verifies the listed size", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-download");
    agent->gcodes = {entry("Cube.gcode", 10, 10)};
    agent->contents["Cube.gcode"] = "abcdefghij";
    agent->range  = 4;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::GCodes, "Cube.gcode"}});
    CHECK(agent->read_sizes == std::vector<std::uint64_t>{10});
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.local_path == (dir.path() / "Cube.gcode").string());
    CHECK(read_bytes(file.local_path) == "abcdefghij");
    CHECK_FALSE(boost::filesystem::exists(file.local_path + ".tmp"));
    CHECK(file.DownloadProgress() == 100);
    CHECK(file.IsDownload());
    CHECK(file.download == nullptr);
    bool                         checked = false;
    std::optional<std::string>   checked_path;
    fs->DownloadCheckFile(0, [&](std::optional<std::string> path) {
        checked      = true;
        checked_path = std::move(path);
    });
    CHECK(wait_until([&] { return checked; }));
    REQUIRE(checked_path.has_value());
    CHECK(*checked_path == file.local_path);
    boost::system::error_code ec;
    boost::filesystem::remove(file.local_path, ec);
    checked = false;
    checked_path.reset();
    fs->DownloadCheckFile(0, [&](std::optional<std::string> path) {
        checked      = true;
        checked_path = std::move(path);
    });
    CHECK(wait_until([&] { return checked; }));
    CHECK_FALSE(checked_path.has_value());
    CHECK_FALSE(fs->GetFile(0).IsDownload());
    CHECK(fs->GetFile(0).local_path.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system recognises existing local downloads by size", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-check");
    agent->gcodes = {entry("Cube.gcode", 3, 2), entry("Vase.gcode.3mf", 4, 1)};
    connect();
    list(PrinterFileSystem::F_MODEL);
    write_bytes(dir.path() / "Cube.gcode", "abc");
    write_bytes(dir.path() / "Vase.gcode.3mf", "xy");
    fs->DownloadCheckFiles(dir.string());
    CHECK(wait_until([&] { return fs->GetFile(0).IsDownload(); }));
    CHECK(fs->GetFile(0).local_path == (dir.path() / "Cube.gcode").string());
    CHECK_FALSE(fs->GetFile(1).IsDownload());
    CHECK(fs->GetFile(1).local_path.empty());
    bool                       checked0 = false;
    std::optional<std::string> checked0_path;
    fs->DownloadCheckFile(0, [&](std::optional<std::string> path) {
        checked0      = true;
        checked0_path = std::move(path);
    });
    CHECK(wait_until([&] { return checked0; }));
    CHECK(checked0_path.has_value());
    bool                       checked1 = false;
    std::optional<std::string> checked1_path;
    fs->DownloadCheckFile(1, [&](std::optional<std::string> path) {
        checked1      = true;
        checked1_path = std::move(path);
    });
    CHECK(wait_until([&] { return checked1; }));
    CHECK_FALSE(checked1_path.has_value());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system downloads empty and binary files unchanged", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-binary");
    SECTION("an empty file succeeds with an empty local file")
    {
        agent->timelapse = {entry("empty.mp4", 0, 10)};
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        CHECK(agent->read_sizes == std::vector<std::uint64_t>{0});
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.DownloadProgress() == 100);
        CHECK(boost::filesystem::exists(file.local_path));
        CHECK(read_bytes(file.local_path).empty());
    }

    SECTION("binary contents survive unchanged")
    {
        const std::string binary("\x00\x01\xFF\xFE\x7F\x80", 6);
        agent->timelapse = {entry("bin.mp4", 6, 10)};
        agent->contents["bin.mp4"] = binary;
        agent->range = 2;
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.DownloadProgress() == 100);
        CHECK(read_bytes(file.local_path) == binary);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system remembers each file's root and listed size for downloads", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-roots");
    agent->gcodes    = {entry("Model.gcode", 3, 10)};
    agent->timelapse = {entry("Clip.mp4", 5, 20)};
    agent->contents["Model.gcode"] = "abc";
    agent->contents["Clip.mp4"]    = "12345";
    agent->range = 5;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    CHECK(agent->read_sizes == std::vector<std::uint64_t>{3, 5});
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{
                             {PrinterFileRoot::GCodes, "Model.gcode"},
                             {PrinterFileRoot::Timelapse, "Clip.mp4"}});
    CHECK(read_bytes(dir.path() / "Model.gcode") == "abc");
    CHECK(read_bytes(dir.path() / "Clip.mp4") == "12345");
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports download failures and update requirements", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-fail");
    SECTION("an update requirement marks the download incomplete")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->read_done_results["video_1.mp4"] = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.download == nullptr);
        CHECK(file.DownloadProgress() == -2);
        CHECK_FALSE(boost::filesystem::exists(dest));
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("a read failure marks the download incomplete")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->read_done_results["video_1.mp4"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.DownloadProgress() == -2);
        CHECK_FALSE(boost::filesystem::exists(dest));
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("a short read fails the listed size check")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->contents["video_1.mp4"] = "abc";
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.DownloadProgress() == -2);
        CHECK(agent->reads.size() == 1);
        CHECK_FALSE(boost::filesystem::exists(dest));
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("an oversized read fails the listed size check")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->timelapse = {entry("video_1.mp4", 2, 10)};
        agent->contents["video_1.mp4"] = "abcd";
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.DownloadProgress() == -2);
        CHECK_FALSE(boost::filesystem::exists(dest));
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("a checksum error marks the download incomplete")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->read_done_results["video_1.mp4"] = -16;
        int completion = 0;
        fs->Bind(EVT_DOWNLOAD, [&](wxCommandEvent &event) {
            if (event.GetExtraLong() > PrinterFileSystem::CONTINUE)
                completion = int(event.GetExtraLong());
        });
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.DownloadProgress() == -2);
        CHECK(completion == PrinterFileSystem::FILE_CHECK_ERR);
        CHECK_FALSE(boost::filesystem::exists(dest));
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("a return-only read failure marks the download incomplete")
    {
        const std::string dest = (dir.path() / "video_1.mp4").string();
        agent->read_invoke = false;
        agent->read_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.local_path.empty());
        CHECK(file.DownloadProgress() == -2);
        CHECK(agent->reads.size() == 1);
        CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    }

    SECTION("a synchronous download callback followed by a nonzero return succeeds once")
    {
        agent->gcodes = {entry("Cube.gcode", 2, 10)};
        agent->contents["Cube.gcode"] = "ab";
        agent->read_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        const PrinterFileSystem::File& file = fs->GetFile(0);
        CHECK(file.DownloadProgress() == 100);
        CHECK(read_bytes(file.local_path) == "ab");
        CHECK_FALSE(boost::filesystem::exists(file.local_path + ".tmp"));
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system maps download completion error codes", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-complete-map");

    auto download_and_capture = [&](int raw_result) {
        agent->read_done_results["video_1.mp4"] = raw_result;
        auto completion_results = std::make_shared<std::vector<int>>();
        fs->Bind(EVT_DOWNLOAD, [completion_results](wxCommandEvent& event) {
            const int result = int(event.GetExtraLong());
            if (result > PrinterFileSystem::CONTINUE)
                completion_results->push_back(result);
        });
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        pump_events();
        return *completion_results;
    };

    SECTION("cancellation maps to ERROR_CANCEL")
    {
        const std::vector<int> results = download_and_capture(NetworkErrCanceled);
        REQUIRE(results.size() == 1);
        CHECK(results[0] == PrinterFileSystem::ERROR_CANCEL);
        CHECK_FALSE(fs->GetFile(0).IsDownload());
        CHECK(fs->GetFile(0).DownloadProgress() == -2);
    }

    SECTION("a missing file maps to FILE_NO_EXIST")
    {
        const std::vector<int> results = download_and_capture(NetworkErrFileNotExist);
        REQUIRE(results.size() == 1);
        CHECK(results[0] == PrinterFileSystem::FILE_NO_EXIST);
        CHECK(fs->GetFile(0).download == nullptr);
        CHECK(fs->GetFile(0).DownloadProgress() == -2);
    }

    SECTION("a refusal maps to a non-connection error")
    {
        const std::vector<int> results = download_and_capture(ORCA_NETWORK_ERR_REQUEST_FAILED);
        REQUIRE(results.size() == 1);
        CHECK(results[0] == PrinterFileSystem::ERROR_LIST);
        CHECK(results[0] != PrinterFileSystem::ERROR_PIPE);
        CHECK(fs->GetFile(0).download == nullptr);
        CHECK(fs->GetFile(0).DownloadProgress() == -2);
    }

    SECTION("a local I/O error keeps priority over a remote cancellation")
    {
        agent->read_defer = true;
        auto completion_results = std::make_shared<std::vector<int>>();
        fs->Bind(EVT_DOWNLOAD, [completion_results](wxCommandEvent& event) {
            const int result = int(event.GetExtraLong());
            if (result > PrinterFileSystem::CONTINUE)
                completion_results->push_back(result);
        });
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        fs->DownloadFiles(0, dir.string());
        PrinterFileChunkFn chunk = agent->take_chunk_callback();
        PrinterFileReadFn  done  = agent->take_done_callback();
        REQUIRE(chunk);
        REQUIRE(done);
        CHECK_FALSE(chunk(2, "cd"));
        done(NetworkErrCanceled);
        pump_events();
        REQUIRE(completion_results->size() == 1);
        CHECK((*completion_results)[0] == PrinterFileSystem::FILE_SIZE_ERR);
        CHECK((*completion_results)[0] != PrinterFileSystem::ERROR_CANCEL);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system rejects a corrupt same-size local download by its recorded checksum", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-corrupt");
    agent->gcodes = {entry("Cube.gcode", 3, 2), entry("Vase.gcode.3mf", 4, 1)};
    agent->contents["Cube.gcode"] = "abc";
    agent->contents["Vase.gcode.3mf"] = "wxyz";
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DownloadFiles(static_cast<size_t>(-1), dir.string());
    pump_events();
    REQUIRE(fs->GetFile(0).DownloadProgress() == 100);
    REQUIRE(fs->GetFile(1).DownloadProgress() == 100);

    write_bytes(dir.path() / "Cube.gcode", "xyz");
    fs->DownloadCheckFiles(dir.string());
    CHECK(wait_until([&] { return !fs->GetFile(0).IsDownload(); }));
    CHECK(fs->GetFile(0).local_path.empty());
    CHECK(fs->GetFile(1).IsDownload());

    write_bytes(dir.path() / "Vase.gcode.3mf", "zyxw");
    bool                       checked = false;
    std::optional<std::string> checked_path;
    fs->DownloadCheckFile(1, [&](std::optional<std::string> path) {
        checked      = true;
        checked_path = std::move(path);
    });
    CHECK(wait_until([&] { return checked; }));
    CHECK_FALSE(checked_path.has_value());
    CHECK_FALSE(fs->GetFile(1).IsDownload());
    CHECK(fs->GetFile(1).local_path.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system discards stale local download verification", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-stale-check");
    agent->gcodes = {entry("Cube.gcode", 3, 2), entry("Vase.gcode.3mf", 4, 1)};
    agent->contents["Cube.gcode"]     = "abc";
    agent->contents["Vase.gcode.3mf"] = "wxyz";
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DownloadFiles(static_cast<size_t>(-1), dir.string());
    pump_events();
    REQUIRE(fs->GetFile(0).DownloadProgress() == 100);
    REQUIRE(fs->GetFile(1).DownloadProgress() == 100);
    const std::string cube_path = fs->GetFile(0).local_path;
    const std::string vase_path = fs->GetFile(1).local_path;

    SECTION("after detach")
    {
        write_bytes(cube_path, "xyz");
        bool called = false;
        fs->DownloadCheckFile(0, [&](std::optional<std::string>) { called = true; });
        fs->Detach();
        for (int i = 0; i < 30; ++i) {
            pump_events();
            if (wxTheApp != nullptr)
                wxTheApp->Yield(true);
            wxMilliSleep(2);
        }
        CHECK_FALSE(called);
    }

    SECTION("after relist")
    {
        write_bytes(cube_path, "xyz");
        bool old_called = false;
        fs->DownloadCheckFile(0, [&](std::optional<std::string>) { old_called = true; });
        fs->ListAllFiles();
        pump_events();
        write_bytes(cube_path, "abc");
        bool fresh_called = false;
        fs->DownloadCheckFile(1, [&](std::optional<std::string> path) { fresh_called = path.has_value(); });
        CHECK(wait_until([&] { return fresh_called; }));
        CHECK_FALSE(old_called);
        CHECK(fs->GetFile(0).IsDownload());
        CHECK(fs->GetFile(0).local_path == cube_path);
        CHECK(fs->GetFile(1).IsDownload());
        CHECK(fs->GetFile(1).local_path == vase_path);
    }

    SECTION("after replacement")
    {
        write_bytes(cube_path, "xyz");
        bool old_called = false;
        fs->DownloadCheckFile(0, [&](std::optional<std::string>) { old_called = true; });
        write_bytes(cube_path, "abc");
        bool                       new_called = false;
        std::optional<std::string> new_path;
        fs->DownloadCheckFile(0, [&](std::optional<std::string> path) {
            new_called = true;
            new_path   = std::move(path);
        });
        CHECK(wait_until([&] { return new_called; }));
        CHECK_FALSE(old_called);
        REQUIRE(new_path.has_value());
        CHECK(*new_path == cube_path);
        CHECK(fs->GetFile(0).IsDownload());
        CHECK(fs->GetFile(0).local_path == cube_path);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system does not overwrite an active download with verification", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-active-check");
    agent->gcodes = {entry("Cube.gcode", 3, 10), entry("Vase.gcode.3mf", 4, 9)};
    agent->contents["Cube.gcode"]     = "abc";
    agent->contents["Vase.gcode.3mf"] = "wxyz";
    agent->read_defer                 = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    write_bytes(dir.path() / "Cube.gcode", "abc");
    write_bytes(dir.path() / "Vase.gcode.3mf", "wxyz");
    fs->DownloadCheckFiles(dir.string());
    fs->DownloadFiles(0, dir.string());
    REQUIRE(fs->GetFile(0).DownloadProgress() == -1);
    CHECK(wait_until([&] { return fs->GetFile(1).IsDownload(); }));
    CHECK(fs->GetFile(0).DownloadProgress() == -1);
    CHECK(fs->GetFile(0).local_path.empty());
    fs->DownloadCancel(0);
    pump_events();
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system rejects a download chunk at the wrong offset", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-offset");
    const std::string dest = (dir.path() / "video_1.mp4").string();
    agent->timelapse = {entry("video_1.mp4", 4, 10)};
    agent->contents["video_1.mp4"] = "abcd";
    agent->read_defer = true;
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->DownloadFiles(0, dir.string());
    PrinterFileChunkFn chunk = agent->take_chunk_callback();
    PrinterFileReadFn  done  = agent->take_done_callback();
    REQUIRE(chunk);
    REQUIRE(done);
    CHECK_FALSE(chunk(2, "cd"));
    done(0);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.local_path.empty());
    CHECK(file.DownloadProgress() == -2);
    CHECK_FALSE(boost::filesystem::exists(dest));
    CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system hashes unsafe download names inside the destination directory", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-unsafe-name");
    const std::string unsafe_name = GENERATE("../evil.gcode", "sub/evil.gcode", "bad:name.gcode", "trailing.");
    CAPTURE(unsafe_name);
    PrinterFileEntry unsafe;
    unsafe.path     = "Cube.gcode";
    unsafe.name     = unsafe_name;
    unsafe.size     = 3;
    unsafe.modified = 10;
    agent->gcodes = {unsafe};
    agent->contents["Cube.gcode"] = "abc";
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    const boost::filesystem::path local(file.local_path);
    CHECK(local.parent_path().lexically_normal() == dir.path().lexically_normal());
    CHECK(local.filename().string().rfind("download_", 0) == 0);
    CHECK(local.filename().string().find('/') == std::string::npos);
    CHECK(local.filename().string().find('\\') == std::string::npos);
    CHECK(read_bytes(file.local_path) == "abc");
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system preserves a pre-existing tmp file while publishing a download", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-tmp-preserve");
    agent->gcodes = {entry("Cube.gcode", 3, 10)};
    agent->contents["Cube.gcode"] = "abc";
    const boost::filesystem::path dest = dir.path() / "Cube.gcode";
    const boost::filesystem::path tmp  = dir.path() / "Cube.gcode.tmp";
    write_bytes(tmp, "keep");
    write_bytes(dest, "old");
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.DownloadProgress() == 100);
    CHECK(read_bytes(dest) == "abc");
    CHECK(boost::filesystem::exists(tmp));
    CHECK(read_bytes(tmp) == "keep");
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system preserves the destination when publishing a download fails", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-publish-fail");
    agent->gcodes = {entry("Cube.gcode", 3, 10)};
    agent->contents["Cube.gcode"] = "abc";
    const boost::filesystem::path dest = dir.path() / "Cube.gcode";
    boost::filesystem::create_directories(dest);
    write_bytes(dest / "marker", "keep");
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.local_path.empty());
    CHECK(file.DownloadProgress() == -2);
    CHECK(boost::filesystem::is_directory(dest));
    CHECK(read_bytes(dest / "marker") == "keep");
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system cancels a download before its first chunk", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-early");
    const std::string dest = (dir.path() / "video_1.mp4").string();
    agent->timelapse = {entry("video_1.mp4", 10, 10)};
    agent->contents["video_1.mp4"] = "abcdefghij";
    agent->read_defer = true;
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->DownloadFiles(0, dir.string());
    PrinterFileChunkFn chunk = agent->take_chunk_callback();
    PrinterFileReadFn  done  = agent->take_done_callback();
    REQUIRE(chunk);
    REQUIRE(done);

    fs->DownloadCancel(0);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK_FALSE(file.IsDownload());
    CHECK(file.local_path.empty());
    CHECK(file.DownloadProgress() == -2);
    CHECK_FALSE(chunk(0, "abcd"));
    done(0);
    pump_events();
    CHECK(fs->GetFile(0).local_path.empty());
    CHECK_FALSE(boost::filesystem::exists(dest));
    CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system cancels an active download and drops later chunks", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-cancel");
    agent->timelapse = {entry("video_1.mp4", 10, 10)};
    agent->contents["video_1.mp4"] = "abcdefghij";
    agent->read_defer = true;
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->DownloadFiles(0, dir.string());
    PrinterFileChunkFn chunk = agent->take_chunk_callback();
    PrinterFileReadFn  done  = agent->take_done_callback();
    REQUIRE(chunk);
    REQUIRE(done);
    CHECK(chunk(0, "abcd"));
    pump_events();
    CHECK(fs->GetFile(0).DownloadProgress() == 40);
    fs->DownloadCancel(0);
    pump_events();
    CHECK_FALSE(fs->GetFile(0).IsDownload());
    CHECK(fs->GetFile(0).local_path.empty());
    CHECK_FALSE(chunk(4, "efgh"));
    done(0);
    pump_events();
    CHECK(fs->GetFile(0).local_path.empty());
    CHECK(agent->reads.size() == 1);
    const std::string dest = (dir.path() / "video_1.mp4").string();
    CHECK_FALSE(boost::filesystem::exists(dest));
    CHECK_FALSE(boost::filesystem::exists(dest + ".tmp"));
    CHECK_FALSE(has_part_file(dir.path()));
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system cancels a queued download before it starts", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-queued");
    agent->gcodes = {entry("Cube.gcode", 10, 2), entry("Vase.gcode.3mf", 10, 1)};
    agent->contents["Cube.gcode"] = "abcdefghij";
    agent->contents["Vase.gcode.3mf"] = "klmnopqrst";
    agent->read_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    REQUIRE(fs->GetSelectCount() == 2);
    fs->DownloadFiles(static_cast<size_t>(-1), dir.string());
    REQUIRE(agent->reads.size() == 1);
    PrinterFileChunkFn chunk = agent->take_chunk_callback();
    PrinterFileReadFn  done  = agent->take_done_callback();
    REQUIRE(chunk);
    REQUIRE(done);
    CHECK(fs->GetFile(1).IsDownload());
    fs->DownloadCancel(1);
    CHECK_FALSE(fs->GetFile(1).IsDownload());
    CHECK(fs->GetFile(1).download == nullptr);
    CHECK(chunk(0, "abcdefghij"));
    done(0);
    pump_events();
    CHECK(fs->GetFile(0).DownloadProgress() == 100);
    CHECK(fs->GetFile(0).local_path == (dir.path() / "Cube.gcode").string());
    CHECK(fs->GetFile(1).local_path.empty());
    CHECK(agent->reads.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system downloads selected files in list order", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-queue");
    agent->gcodes = {entry("Cube.gcode", 3, 2), entry("Vase.gcode.3mf", 4, 1)};
    agent->contents["Cube.gcode"] = "abc";
    agent->contents["Vase.gcode.3mf"] = "wxyz";
    agent->range = 2;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DownloadFiles(static_cast<size_t>(-1), dir.string());
    pump_events();
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{
                             {PrinterFileRoot::GCodes, "Cube.gcode"},
                             {PrinterFileRoot::GCodes, "Vase.gcode.3mf"}});
    CHECK(read_bytes(dir.path() / "Cube.gcode") == "abc");
    CHECK(read_bytes(dir.path() / "Vase.gcode.3mf") == "wxyz");
    CHECK(fs->GetFile(0).DownloadProgress() == 100);
    CHECK(fs->GetFile(1).DownloadProgress() == 100);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system deletes a listed model file by its path and a timelapse file by its name", "[PrinterFileSystem]")
{
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    CHECK(agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                 {PrinterFileRoot::GCodes, "Vase.gcode.3mf"}});
    CHECK(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "Cube.gcode");
    fs->DeleteFiles(99);
    pump_events();
    CHECK(agent->deleted.size() == 1);

    PrinterFileEntry no_path;
    no_path.name     = "clip.mp4";
    no_path.path     = "";
    no_path.size     = 5;
    no_path.modified = 10;
    agent->timelapse = {no_path};
    list(PrinterFileSystem::F_TIMELAPSE);
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "clip.mp4");
    fs->DeleteFiles(0);
    pump_events();
    CHECK(agent->deleted.size() == 2);
    CHECK(agent->deleted[1] == std::make_pair(PrinterFileRoot::Timelapse, std::string("clip.mp4")));
    REQUIRE(agent->delete_calls.size() == 2);
    CHECK(agent->delete_calls[1].file.kind == PrinterFileIdentifierKind::Name);
    CHECK(agent->delete_calls[1].file.value == "clip.mp4");
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system keeps legacy name-only timelapse entries separate and deduplicated", "[PrinterFileSystem]")
{
    agent->timelapse = {legacy_entry("legacy.mp4", 5, 20), legacy_entry("legacy.mp4", 4, 10),
                        entry("folder/clip.mp4", 3, 5)};
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).name == "legacy.mp4");
    CHECK(fs->GetFile(0).path.empty());
    CHECK(fs->GetFile(0).identifier_kind == PrinterFileIdentifierKind::Name);
    CHECK(fs->GetFile(1).name == "clip.mp4");
    CHECK(fs->GetFile(1).path == "folder/clip.mp4");
    CHECK(fs->GetFile(1).identifier_kind == PrinterFileIdentifierKind::Path);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system loads a thumbnail for a legacy timelapse name", "[PrinterFileSystem]")
{
    agent->timelapse = {legacy_entry("legacy.mp4", 5, 20)};
    agent->pictures["legacy.mp4"] = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.thumbnail.IsOk());
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    REQUIRE(agent->thumbnail_calls.size() == 1);
    CHECK(agent->thumbnail_calls[0].root == PrinterFileRoot::Timelapse);
    CHECK(agent->thumbnail_calls[0].file.kind == PrinterFileIdentifierKind::Name);
    CHECK(agent->thumbnail_calls[0].file.value == "legacy.mp4");
    CHECK(agent->thumbnail_calls[0].thumbnail.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system groups legacy name and path timelapse deletes separately", "[PrinterFileSystem]")
{
    agent->batch = true;
    agent->timelapse = {legacy_entry("legacy.mp4", 5, 20), entry("folder/clip.mp4", 3, 10)};
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->SelectAll(true);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    REQUIRE(agent->delete_batches.size() == 2);
    CHECK(agent->delete_batches[0].root == PrinterFileRoot::Timelapse);
    CHECK(agent->delete_batches[0].kind == PrinterFileIdentifierKind::Name);
    CHECK(agent->delete_batches[0].paths == std::vector<std::string>{"legacy.mp4"});
    CHECK(agent->delete_batches[1].root == PrinterFileRoot::Timelapse);
    CHECK(agent->delete_batches[1].kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->delete_batches[1].paths == std::vector<std::string>{"folder/clip.mp4"});
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system batches selected deletes when the printer supports it", "[PrinterFileSystem]")
{
    agent->batch = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    REQUIRE(fs->GetSelectCount() == 2);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    REQUIRE(agent->delete_batches.size() == 1);
    CHECK(agent->delete_batches[0].root == PrinterFileRoot::GCodes);
    CHECK(agent->delete_batches[0].paths == std::vector<std::string>{"Vase.gcode.3mf", "Cube.gcode"});
    CHECK(agent->deleted.empty());
    CHECK(fs->GetCount() == 0);
    CHECK(agent->delete_batches.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system deletes selected files sequentially when batching is unsupported", "[PrinterFileSystem]")
{
    agent->batch = false;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    CHECK(agent->delete_batches.empty());
    CHECK(agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                 {PrinterFileRoot::GCodes, "Vase.gcode.3mf"},
                                 {PrinterFileRoot::GCodes, "Cube.gcode"}});
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system drains a large delete selection in batches", "[PrinterFileSystem]")
{
    agent->gcodes.clear();
    for (int i = 0; i < 65; ++i)
        agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 100 - i));
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    REQUIRE(fs->GetSelectCount() == 65);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    CHECK(agent->deleted.size() == 65);
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system handles delete failures and dispatch errors", "[PrinterFileSystem]")
{
    SECTION("a failed single delete retains the entry and clears its pending flag")
    {
        agent->delete_invoke = false;
        agent->delete_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->DeleteFiles(0);
        pump_events();
        CHECK(agent->deleted.size() == 1);
        CHECK(agent->delete_calls.size() == 1);
        REQUIRE(fs->GetCount() == 2);
        CHECK(fs->GetFile(0).name == "Vase.gcode.3mf");
        CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
        pump_events();
        CHECK(agent->delete_calls.size() == 1);
    }

    SECTION("a batch dispatch failure retains every entry and clears pending")
    {
        agent->batch = true;
        agent->delete_batch_dispatch_fail = true;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->SelectAll(true);
        fs->DeleteFiles(static_cast<size_t>(-1));
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
        CHECK(agent->delete_batches[0].paths == std::vector<std::string>{"Vase.gcode.3mf", "Cube.gcode"});
        REQUIRE(fs->GetCount() == 2);
        CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
        CHECK((fs->GetFile(1).flags & PrinterFileSystem::FF_DELETED) == 0);
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
    }

    SECTION("a partial batch failure removes confirmed successes and retains the failed entry")
    {
        agent->batch = true;
        agent->delete_batch_failed = {"Cube.gcode"};
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->SelectAll(true);
        fs->DeleteFiles(static_cast<size_t>(-1));
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
        REQUIRE(fs->GetCount() == 1);
        CHECK(fs->GetFile(0).name == "Cube.gcode");
        CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
    }

    SECTION("a synchronous delete callback followed by a nonzero return deletes once")
    {
        agent->delete_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->DeleteFiles(0);
        pump_events();
        CHECK(agent->deleted.size() == 1);
        CHECK(fs->GetCount() == 1);
    }

    SECTION("a synchronous batch callback followed by a nonzero return deletes once")
    {
        agent->batch               = true;
        agent->delete_batch_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->SelectAll(true);
        fs->DeleteFiles(static_cast<size_t>(-1));
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
        CHECK(fs->GetCount() == 0);
    }

    SECTION("a deferred batch callback after a dispatch failure is ignored")
    {
        agent->batch                = true;
        agent->delete_batch_defer   = true;
        agent->delete_batch_return  = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->SelectAll(true);
        fs->DeleteFiles(static_cast<size_t>(-1));
        REQUIRE(agent->pending_delete_batch);
        PrinterFileDeleteBatchFn late = agent->pending_delete_batch;
        pump_events();
        CHECK(agent->delete_batches.size() == 1);
        REQUIRE(fs->GetCount() == 2);
        PrinterFileDeleteOutcome outcome;
        outcome.answered = true;
        outcome.result   = 0;
        late(outcome);
        pump_events();
        REQUIRE(fs->GetCount() == 2);
        CHECK(agent->delete_batches.size() == 1);
        CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system validates captured file identities before deleting", "[PrinterFileSystem]")
{
    SECTION("a reordered listing deletes the captured file")
    {
        agent->gcodes = {entry("A.gcode", 3, 10), entry("B.gcode", 4, 20)};
        connect();
        list(PrinterFileSystem::F_MODEL);
        REQUIRE(fs->GetFile(0).name == "B.gcode");
        const auto captured = fs->CaptureFiles(0);
        REQUIRE(captured.size() == 1);

        agent->gcodes = {entry("A.gcode", 3, 30), entry("B.gcode", 4, 20)};
        fs->ListAllFiles();
        pump_events();
        REQUIRE(fs->GetFile(0).name == "A.gcode");
        CHECK(fs->DeleteFiles(captured));
        pump_events();
        CHECK(agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                     {PrinterFileRoot::GCodes, "B.gcode"}});
        REQUIRE(fs->GetCount() == 1);
        CHECK(fs->GetFile(0).name == "A.gcode");
    }

    SECTION("a changed or missing target aborts the whole set")
    {
        agent->gcodes = {entry("A.gcode", 3, 10), entry("B.gcode", 4, 20)};
        connect();
        list(PrinterFileSystem::F_MODEL);
        fs->SelectAll(true);
        const auto captured = fs->CaptureFiles(static_cast<size_t>(-1));
        REQUIRE(captured.size() == 2);

        agent->gcodes = {entry("A.gcode", 3, 10), entry("B.gcode", 5, 20)};
        fs->ListAllFiles();
        pump_events();
        CHECK_FALSE(fs->DeleteFiles(captured));
        pump_events();
        CHECK(agent->deleted.empty());

        agent->gcodes = {entry("A.gcode", 3, 10)};
        fs->ListAllFiles();
        pump_events();
        CHECK_FALSE(fs->DeleteFiles(captured));
        pump_events();
        CHECK(agent->deleted.empty());
        CHECK(fs->GetCount() == 1);
    }

    SECTION("the delete root comes from the captured view")
    {
        agent->gcodes    = {entry("clip.gcode", 3, 10)};
        agent->timelapse = {entry("clip.gcode", 5, 20)};
        connect();
        list(PrinterFileSystem::F_TIMELAPSE);
        list(PrinterFileSystem::F_MODEL);
        list(PrinterFileSystem::F_TIMELAPSE);
        REQUIRE(fs->GetCount() == 1);
        fs->DeleteFiles(0);
        pump_events();
        CHECK(agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                     {PrinterFileRoot::Timelapse, "clip.gcode"}});
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system ignores a retained single-delete callback after detach", "[PrinterFileSystem]")
{
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    REQUIRE(agent->pending_delete);
    PrinterFileDeleteFn late = agent->pending_delete;

    auto fresh = boost::make_shared<PrinterFileSystem>();
    fs->Detach();
    fresh->Attach("printer-1", agent, [this] { return device_context(); });
    fresh->SetFileType(PrinterFileSystem::F_MODEL);
    fresh->Start();
    pump_events();
    fresh->ListAllFiles();
    pump_events();
    REQUIRE(fresh->GetCount() == 2);

    late(0);
    pump_events();
    REQUIRE(fresh->GetCount() == 2);
    CHECK(fresh->GetFile(0).name == "Vase.gcode.3mf");
    CHECK(agent->delete_calls.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Sequential deletion stops after detach, quit or provider cancellation", "[PrinterFileSystem]")
{
    const int stop = GENERATE(0, 1, 2);
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DeleteFiles(size_t(-1));
    REQUIRE(agent->pending_delete);
    auto reply = agent->pending_delete;
    if (stop == 0)
        fs->Detach();
    else if (stop == 1)
        fs->Stop(true);
    reply(stop == 2 ? NetworkErrCanceled : 0);
    pump_events();
    CHECK(agent->delete_calls.size() == 1);
    if (stop != 0) {
        REQUIRE(fs->GetCount() == 2);
        CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
        CHECK((fs->GetFile(1).flags & PrinterFileSystem::FF_DELETED) == 0);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Relative paths in a root listing delete without repeated dispatch", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("sub/Cube.gcode", 3, 10)};
    connect();
    list(PrinterFileSystem::F_MODEL);
    REQUIRE(fs->GetCount() == 1);
    fs->DeleteFiles(0);
    pump_events();
    CHECK(agent->delete_calls.size() == 1);
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A bare path in a nested listing can be deleted", "[PrinterFileSystem]")
{
    agent->folders["sub"] = {entry("Cube.gcode", 3, 10)};
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->EnterDirectory("sub");
    fs->ListAllFiles();
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    fs->DeleteFiles(0);
    pump_events();
    CHECK(agent->delete_calls.size() == 1);
    CHECK(fs->GetCount() == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Changing type clears undispatched delete flags from the cached list", "[PrinterFileSystem]")
{
    agent->gcodes.clear();
    for (int i = 0; i < 65; ++i)
        agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 100 - i));
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DeleteFiles(size_t(-1));
    REQUIRE(agent->pending_delete);
    auto reply = agent->pending_delete;
    fs->SetFileType(PrinterFileSystem::F_TIMELAPSE);
    agent->delete_defer = false;
    reply(0);
    pump_events();
    fs->SetFileType(PrinterFileSystem::F_MODEL);
    REQUIRE(fs->GetCount() == 1);
    for (size_t i = 0; i < fs->GetCount(); ++i)
        CHECK((fs->GetFile(i).flags & PrinterFileSystem::FF_DELETED) == 0);
    CHECK(agent->delete_calls.size() == 64);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Same timestamp replacement does not inherit active download or selection", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-replace-download");
    agent->gcodes = {entry("Cube.gcode", 3, 10)};
    agent->read_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DownloadFiles(0, dir.string());
    auto chunk = agent->take_chunk_callback();
    auto done = agent->take_done_callback();
    REQUIRE(chunk);
    REQUIRE(done);
    agent->gcodes = {entry("Cube.gcode", 5, 10)};
    fs->ListAllFiles();
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK_FALSE(fs->GetFile(0).IsSelect());
    CHECK_FALSE(fs->GetFile(0).IsDownload());
    CHECK(fs->GetFile(0).local_path.empty());
    CHECK(chunk(0, "abc"));
    done(0);
    pump_events();
    CHECK_FALSE(fs->GetFile(0).IsDownload());
    CHECK(fs->GetFile(0).local_path.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A thumbnail arriving after a replacement listing is discarded", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 3, 10)};
    agent->capabilities.metadata = false;
    agent->thumbnail_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 1);
    REQUIRE(agent->pending_thumbnail);
    auto reply = agent->pending_thumbnail;
    agent->gcodes = {entry("Cube.gcode", 5, 10)};
    fs->ListAllFiles();
    pump_events();
    reply(0, make_png_bytes());
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).size == 5);
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_THUMNAIL) == 0);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system retains the first failed batch before deleting the next group", "[PrinterFileSystem]")
{
    agent->batch = true;
    agent->timelapse = {legacy_entry("legacy.mp4", 5, 20), entry("folder/clip.mp4", 3, 10)};
    PrinterFileDeleteOutcome first;
    first.answered = true;
    first.result   = -1;
    first.reason   = "refused";
    first.failed   = {"legacy.mp4"};
    PrinterFileDeleteOutcome second;
    second.answered = true;
    second.result   = 0;
    agent->delete_batch_scripted = {first, second};
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->SelectAll(true);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    REQUIRE(agent->delete_batches.size() == 2);
    CHECK(agent->delete_batches[0].kind == PrinterFileIdentifierKind::Name);
    CHECK(agent->delete_batches[0].paths == std::vector<std::string>{"legacy.mp4"});
    CHECK(agent->delete_batches[1].kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->delete_batches[1].paths == std::vector<std::string>{"folder/clip.mp4"});
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "legacy.mp4");
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
    pump_events();
    CHECK(agent->delete_batches.size() == 2);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Pausing with Stop is not a delete cancellation", "[PrinterFileSystem]")
{
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    REQUIRE(agent->pending_delete);
    PrinterFileDeleteFn late = agent->pending_delete;
    fs->Stop(false);
    pump_events();
    CHECK(fs->GetCount() == 2);
    late(0);
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "Cube.gcode");
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Quitting with Stop cancels a pending delete and clears its pending flag", "[PrinterFileSystem]")
{
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    REQUIRE(agent->pending_delete);
    PrinterFileDeleteFn late = agent->pending_delete;
    fs->Stop(true);
    pump_events();
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).name == "Vase.gcode.3mf");
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
    late(0);
    pump_events();
    REQUIRE(fs->GetCount() == 2);
    CHECK(agent->delete_calls.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system retains every file when a batch reply is unanswered", "[PrinterFileSystem]")
{
    agent->batch = true;
    PrinterFileDeleteOutcome unanswered;
    unanswered.answered = false;
    unanswered.result   = PrinterFileSystem::ERROR_PIPE;
    agent->delete_batch_scripted = {unanswered};
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SelectAll(true);
    fs->DeleteFiles(static_cast<size_t>(-1));
    pump_events();
    REQUIRE(agent->delete_batches.size() == 1);
    REQUIRE(fs->GetCount() == 2);
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
    CHECK((fs->GetFile(1).flags & PrinterFileSystem::FF_DELETED) == 0);
    pump_events();
    CHECK(agent->delete_batches.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system ignores duplicate single-delete callbacks", "[PrinterFileSystem]")
{
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    REQUIRE(agent->pending_delete);
    PrinterFileDeleteFn late = agent->pending_delete;
    late(0);
    late(0);
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "Cube.gcode");
    CHECK(agent->delete_calls.size() == 1);
    late(0);
    pump_events();
    CHECK(fs->GetCount() == 1);
    CHECK(agent->delete_calls.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A same-name replacement is neither removed nor deleted by a late delete reply", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 3, 10)};
    agent->delete_defer = true;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->DeleteFiles(0);
    pump_events();
    REQUIRE(agent->pending_delete);
    PrinterFileDeleteFn late = agent->pending_delete;

    agent->gcodes = {entry("Cube.gcode", 5, 20)};
    fs->ListAllFiles();
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).size == 5);
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);

    late(0);
    pump_events();
    REQUIRE(fs->GetCount() == 1);
    CHECK(fs->GetFile(0).name == "Cube.gcode");
    CHECK(fs->GetFile(0).size == 5);
    CHECK((fs->GetFile(0).flags & PrinterFileSystem::FF_DELETED) == 0);
    CHECK(agent->delete_calls.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Preview requests metadata and thumbnails independently", "[PrinterFileSystem]")
{
    const bool can_metadata  = GENERATE(false, true);
    const bool can_thumbnail = GENERATE(false, true);
    CAPTURE(can_metadata, can_thumbnail);
    agent->gcodes = {entry("Cube.gcode", 1000, 10)};
    agent->capabilities.metadata  = can_metadata;
    agent->capabilities.thumbnail = can_thumbnail;
    PrinterFileMetadata meta;
    meta.estimated_time  = 60;
    meta.filament_weight = 1.5;
    meta.thumbnail       = "Metadata/plate_1.png";
    agent->metadata_by_path["Cube.gcode"] = meta;
    agent->pictures["Cube.gcode"]          = make_png_bytes();
    agent->pictures["Metadata/plate_1.png"] = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 1);
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    if (can_metadata) {
        CHECK(agent->metadata_paths == std::vector<std::string>{"Cube.gcode"});
        CHECK(file.Metadata("Time", "") == "1m");
    } else {
        CHECK(agent->metadata_paths.empty());
        CHECK(file.Metadata("Time", "").empty());
    }
    if (can_thumbnail) {
        REQUIRE(agent->thumbnail_calls.size() == 1);
        if (can_metadata)
            CHECK(agent->thumbnail_calls[0].thumbnail == "Metadata/plate_1.png");
        else
            CHECK(agent->thumbnail_calls[0].thumbnail.empty());
    } else {
        CHECK(agent->thumbnail_calls.empty());
    }
    CHECK(file.thumbnail.IsOk());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "A metadata failure still requests the default thumbnail when thumbnails are supported", "[PrinterFileSystem]")
{
    agent->gcodes = {entry("Cube.gcode", 1000, 10)};
    agent->metadata_result_by_path["Cube.gcode"] = ORCA_NETWORK_ERR_REQUEST_FAILED;
    agent->pictures["Cube.gcode"] = make_png_bytes();
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->SetFocusRange(0, 1);
    pump_events();
    REQUIRE(agent->metadata_paths.size() == 1);
    REQUIRE(agent->thumbnail_calls.size() == 1);
    CHECK(agent->thumbnail_calls[0].thumbnail.empty());
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.Metadata("Time", "").empty());
    CHECK((file.flags & PrinterFileSystem::FF_THUMNAIL) != 0);
    CHECK(file.thumbnail.IsOk());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "The composed storage actions expose the opaque selector and drive the placeholder and name policy", "[PrinterFileSystem]")
{
    agent->actions.stored_print              = StoredPrintMode::StoredPath;
    agent->actions.allow_all_listed_models   = true;
    agent->actions.internal_storage_selector = "provider-storage-token";
    agent->actions.placeholder_asset         = "printer_file";
    connect();
    CHECK(fs->GetInternalStorageSelector() == "provider-storage-token");
    CHECK(fs->GetStorageActions().internal_storage_selector == "provider-storage-token");
    CHECK(fs->GetStorageActions().placeholder_asset == "printer_file");
    list(PrinterFileSystem::F_MODEL);
    CHECK(fs->GetCapabilities().list);
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).thumbnail.IsOk());
    PrinterFileSystem::File project;
    project.name = "Project.3mf";
    CHECK(fs->PrintPlan(project).mode == StoredPrintMode::StoredPath);

    agent->actions.placeholder_asset = "";
    fs->UpdateDeviceState();
    fs->ListAllFiles();
    pump_events();
    REQUIRE(fs->GetCount() == 2);
    CHECK(fs->GetFile(0).thumbnail.IsOk());
    CHECK(fs->GetStorageActions().placeholder_asset.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Print plans distinguish stored G-code, projects, archive models and directories", "[PrinterFileSystem]")
{
    SECTION("stored-path printing needs metadata only for sliced projects")
    {
        agent->actions.stored_print = StoredPrintMode::StoredPath;
        connect();
        PrinterFileSystem::File gcode;
        gcode.name = "Cube.gcode";
        gcode.path = "Cube.gcode";
        const PrinterFileSystem::StoredPrintPlan gcode_plan = fs->PrintPlan(gcode);
        CHECK(gcode_plan.mode == StoredPrintMode::StoredPath);
        CHECK_FALSE(gcode_plan.needs_plate_metadata);

        PrinterFileSystem::File project;
        project.name = "Vase.GCODE.3MF";
        project.path = "Vase.GCODE.3MF";
        const PrinterFileSystem::StoredPrintPlan project_plan = fs->PrintPlan(project);
        CHECK(project_plan.mode == StoredPrintMode::StoredPath);
        CHECK(project_plan.needs_plate_metadata);

        agent->capabilities.metadata = false;
        fs->UpdateDeviceState();
        CHECK(fs->PrintPlan(project).mode == StoredPrintMode::NoPrint);

        PrinterFileSystem::File other;
        other.name = "notes.txt";
        other.path = "notes.txt";
        CHECK(fs->PrintPlan(other).mode == StoredPrintMode::NoPrint);
        other.is_dir = true;
        CHECK(fs->PrintPlan(other).mode == StoredPrintMode::NoPrint);
    }

    SECTION("archive printing uses the read capability regardless of metadata or download permission")
    {
        agent->actions.stored_print          = StoredPrintMode::ModelArchive;
        agent->actions.allow_model_download  = false;
        agent->actions.allow_all_listed_models = true;
        agent->capabilities.metadata         = false;
        connect();
        CHECK_FALSE(fs->GetStorageCapabilities().model_download);
        PrinterFileSystem::File project;
        project.name = "Project.3mf";
        project.path = "Project.3mf";
        const PrinterFileSystem::StoredPrintPlan plan = fs->PrintPlan(project);
        CHECK(plan.mode == StoredPrintMode::ModelArchive);
        CHECK_FALSE(plan.needs_plate_metadata);

        agent->capabilities.read = false;
        fs->UpdateDeviceState();
        CHECK(fs->PrintPlan(project).mode == StoredPrintMode::NoPrint);
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system runs storage mutations and refreshes the listing", "[PrinterFileSystem]")
{
    connect();
    list(PrinterFileSystem::F_MODEL);
    const std::size_t lists_before = agent->listed.size();
    fs->MakeDirectory("folder");
    pump_events();
    REQUIRE(agent->changes.size() == 1);
    CHECK(agent->changes[0].kind == "mkdir");
    CHECK(agent->changes[0].dev_id == "printer-1");
    CHECK(agent->changes[0].path == "folder");
    CHECK(agent->listed.size() == lists_before + 1);

    fs->RemoveDirectory("folder");
    pump_events();
    REQUIRE(agent->changes.size() == 2);
    CHECK(agent->changes[1].kind == "rmdir");
    CHECK(agent->changes[1].path == "folder");
    CHECK(agent->listed.size() == lists_before + 2);

    fs->MoveFile("a.gcode", "folder/a.gcode");
    pump_events();
    REQUIRE(agent->changes.size() == 3);
    CHECK(agent->changes[2].kind == "move");
    CHECK(agent->changes[2].path == "a.gcode");
    CHECK(agent->changes[2].to == "folder/a.gcode");
    CHECK(agent->listed.size() == lists_before + 3);
    CHECK(refused_calls.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system gates storage mutations by composed capabilities", "[PrinterFileSystem]")
{
    agent->capabilities.move = false;
    rejected_commands.insert("files.mkdir");
    connect();
    CHECK_FALSE(fs->GetStorageCapabilities().move);
    CHECK_FALSE(fs->GetStorageCapabilities().mkdir);
    CHECK(fs->GetStorageCapabilities().rmdir);
    fs->MoveFile("a.gcode", "b.gcode");
    pump_events();
    CHECK(agent->changes.empty());
    fs->MakeDirectory("folder");
    pump_events();
    CHECK(agent->changes.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports a refused storage mutation", "[PrinterFileSystem]")
{
    agent->mutation_change.answered = true;
    agent->mutation_change.result   = -14;
    agent->mutation_change.reason   = "denied";
    connect();
    list(PrinterFileSystem::F_MODEL);
    const std::size_t lists_before = agent->listed.size();
    fs->MakeDirectory("folder");
    pump_events();
    CHECK(agent->changes.size() == 1);
    REQUIRE(note_calls.size() == 1);
    CHECK(note_calls[0].command == "files.mkdir");
    CHECK(note_calls[0].result == -14);
    CHECK(note_calls[0].reason == "denied");
    REQUIRE(refused_calls.size() == 1);
    CHECK(refused_calls[0].first == "files.mkdir");
    CHECK(refused_calls[0].second == "denied");
    CHECK(agent->listed.size() == lists_before);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system hides a storage mutation the printer refuses as unsupported", "[PrinterFileSystem]")
{
    hide_unsupported = true;
    agent->mutation_change.answered = false;
    agent->mutation_change.result   = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    agent->mutation_change.reason   = "unsupported";
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->MakeDirectory("folder");
    pump_events();
    CHECK(agent->changes.size() == 1);
    REQUIRE(note_calls.size() == 1);
    CHECK(note_calls[0].command == "files.mkdir");
    CHECK_FALSE(fs->GetStorageCapabilities().mkdir);
    CHECK_FALSE(fs->GetCapabilities().mkdir);
    CHECK(refused_calls.empty());
    fs->MakeDirectory("another");
    pump_events();
    CHECK(agent->changes.size() == 1);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system leaves a device error diagnostic to the device context", "[PrinterFileSystem]")
{
    agent->mutation_change.answered = true;
    agent->mutation_change.result   = -3;
    agent->mutation_change.reason   = "hardware";
    agent->mutation_change.err_code = 7;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->MoveFile("a.gcode", "b.gcode");
    pump_events();
    CHECK(agent->changes.size() == 1);
    REQUIRE(note_calls.size() == 1);
    CHECK(note_calls[0].command == "files.move");
    CHECK(refused_calls.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reports a storage mutation dispatch failure", "[PrinterFileSystem]")
{
    agent->mutation_invoke = false;
    agent->mutation_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    connect();
    list(PrinterFileSystem::F_MODEL);
    fs->RemoveDirectory("folder");
    pump_events();
    CHECK(agent->changes.size() == 1);
    REQUIRE(note_calls.size() == 1);
    CHECK(note_calls[0].command == "files.rmdir");
    CHECK(note_calls[0].result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    REQUIRE(refused_calls.size() == 1);
    CHECK(refused_calls[0].first == "files.rmdir");
    CHECK(refused_calls[0].second.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system falls back to a full read when model archive fetching is unsupported", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->contents["Vase.gcode.3mf"] = "archive bytes";
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data;
    const bool started = fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    });
    CHECK(started);
    CHECK_FALSE(fs->FetchModel(0, [](int, std::string const &) {}));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    CHECK(data == "archive bytes");
    CHECK(agent->metadata_paths.empty());
    REQUIRE(agent->archive_requests.size() == 1);
    CHECK(agent->archive_requests[0].dev_id == "printer-1");
    CHECK(agent->archive_requests[0].root == PrinterFileRoot::GCodes);
    CHECK(agent->archive_requests[0].file.kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->archive_requests[0].file.value == "Vase.gcode.3mf");
    CHECK(agent->archive_requests[0].size == 2000);
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::GCodes, "Vase.gcode.3mf"}});
    CHECK(agent->read_sizes == std::vector<std::uint64_t>{2000});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system fetches a model archive through the archive operation", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->archive_supported = true;
    agent->archive_bytes     = "zip archive";
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data;
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    CHECK(data == "zip archive");
    CHECK(agent->metadata_paths.empty());
    REQUIRE(agent->archive_requests.size() == 1);
    CHECK(agent->archive_requests[0].root == PrinterFileRoot::GCodes);
    CHECK(agent->archive_requests[0].file.kind == PrinterFileIdentifierKind::Path);
    CHECK(agent->archive_requests[0].file.value == "Vase.gcode.3mf");
    CHECK(agent->archive_requests[0].size == 2000);
    CHECK(agent->reads.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system fetches a model archive without requesting metadata", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->capabilities.metadata = false;
    agent->metadata_result_by_path["Vase.gcode.3mf"] = ORCA_NETWORK_ERR_REQUEST_FAILED;
    agent->archive_supported = true;
    agent->archive_bytes     = "zip archive";
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data;
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    CHECK(data == "zip archive");
    CHECK(agent->metadata_paths.empty());
    REQUIRE(agent->archive_requests.size() == 1);
    CHECK(agent->archive_requests[0].file.value == "Vase.gcode.3mf");
    CHECK(agent->reads.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system does not fall back when model archive fetching fails", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    connect();
    list(PrinterFileSystem::F_MODEL);
    SECTION("a request failure answers ERROR_PIPE")
    {
        agent->archive_supported = true;
        agent->archive_result    = ORCA_NETWORK_ERR_REQUEST_FAILED;
        int result = -1;
        int calls = 0;
        std::string data = "kept";
        REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
            result = r;
            data = bytes;
            ++calls;
        }));
        pump_events();
        CHECK(calls == 1);
        CHECK(result == PrinterFileSystem::ERROR_PIPE);
        CHECK(data.empty());
        REQUIRE(agent->archive_requests.size() == 1);
        CHECK(agent->reads.empty());
    }

    SECTION("an update requirement answers PRINTER_UPDATE_REQUIRED")
    {
        agent->archive_supported = true;
        agent->archive_result    = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        int result = -1;
        int calls = 0;
        std::string data = "kept";
        REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
            result = r;
            data = bytes;
            ++calls;
        }));
        pump_events();
        CHECK(calls == 1);
        CHECK(result == PrinterFileSystem::PRINTER_UPDATE_REQUIRED);
        CHECK(data.empty());
        CHECK(agent->reads.empty());
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system falls back when archive fetch reports unsupported", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->contents["Vase.gcode.3mf"] = "full archive bytes";
    agent->archive_supported = true;
    agent->archive_result    = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data;
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    CHECK(data == "full archive bytes");
    REQUIRE(agent->archive_requests.size() == 1);
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::GCodes, "Vase.gcode.3mf"}});
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system cancels a model archive fetch without falling back", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    agent->archive_supported = true;
    agent->archive_invoke    = false;
    agent->archive_bytes     = "late archive";
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data = "kept";
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 0);
    REQUIRE(agent->pending_archive);
    REQUIRE(agent->pending_cancelled);
    CHECK_FALSE(agent->pending_cancelled());
    PrinterFileModelArchiveFn late = agent->pending_archive;
    fs->FetchModelCancel();
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::ERROR_CANCEL);
    CHECK(data.empty());
    CHECK(agent->pending_cancelled());
    late(0, "late archive");
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::ERROR_CANCEL);
    CHECK(agent->reads.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system maps model archive fetch failures", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::ModelArchive;
    connect();
    list(PrinterFileSystem::F_MODEL);
    SECTION("an update requirement maps to PRINTER_UPDATE_REQUIRED")
    {
        agent->read_done_results["Vase.gcode.3mf"] = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        int result = -1;
        int calls = 0;
        std::string data = "kept";
        REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
            result = r;
            data = bytes;
            ++calls;
        }));
        pump_events();
        CHECK(calls == 1);
        CHECK(result == PrinterFileSystem::PRINTER_UPDATE_REQUIRED);
        CHECK(data.empty());
    }

    SECTION("another read failure maps to ERROR_PIPE")
    {
        agent->read_done_results["Vase.gcode.3mf"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        int result = -1;
        int calls = 0;
        std::string data = "kept";
        REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
            result = r;
            data = bytes;
            ++calls;
        }));
        pump_events();
        CHECK(calls == 1);
        CHECK(result == PrinterFileSystem::ERROR_PIPE);
        CHECK(data.empty());
    }
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system fetches stored path model metadata", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::StoredPath;
    PrinterFileMetadata meta;
    meta.estimated_time  = 3725;
    meta.filament_weight = 31.6;
    agent->metadata_by_path["Vase.gcode.3mf"] = meta;
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data;
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    const nlohmann::json doc = nlohmann::json::parse(data);
    CHECK(doc.at("estimated_time") == 3725);
    CHECK_THAT(doc.at("filament_weight").get<double>(), WithinAbs(31.6, 1e-9));
    CHECK(agent->metadata_paths == std::vector<std::string>{"Vase.gcode.3mf"});
    CHECK(agent->metadata_batch_calls.empty());
    CHECK(agent->reads.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system returns an empty stored path fetch on metadata failure", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::StoredPath;
    agent->metadata_result_by_path["Vase.gcode.3mf"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data = "kept";
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::SUCCESS);
    CHECK(data.empty());
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system reads a legacy name-only timelapse file by name", "[PrinterFileSystem]")
{
    ScopedTemporaryDir dir("orca-pfs-legacy-read");
    agent->timelapse = {legacy_entry("legacy.mp4", 3, 20)};
    agent->contents["legacy.mp4"] = "abc";
    connect();
    list(PrinterFileSystem::F_TIMELAPSE);
    fs->DownloadFiles(0, dir.string());
    pump_events();
    const PrinterFileSystem::File& file = fs->GetFile(0);
    CHECK(file.DownloadProgress() == 100);
    CHECK(read_bytes(file.local_path) == "abc");
    CHECK(agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::Timelapse, "legacy.mp4"}});
    REQUIRE(agent->read_calls.size() == 1);
    CHECK(agent->read_calls[0].root == PrinterFileRoot::Timelapse);
    CHECK(agent->read_calls[0].file.kind == PrinterFileIdentifierKind::Name);
    CHECK(agent->read_calls[0].file.value == "legacy.mp4");
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system cancels a pending model fetch", "[PrinterFileSystem]")
{
    agent->actions.stored_print = StoredPrintMode::StoredPath;
    agent->metadata_invoke = false;
    connect();
    list(PrinterFileSystem::F_MODEL);
    int result = -1;
    int calls = 0;
    std::string data = "kept";
    REQUIRE(fs->FetchModel(0, [&](int r, std::string const &bytes) {
        result = r;
        data = bytes;
        ++calls;
    }));
    pump_events();
    CHECK(calls == 0);
    REQUIRE(agent->pending_metadata);
    PrinterFileMetadataFn late = agent->pending_metadata;
    fs->FetchModelCancel();
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::ERROR_CANCEL);
    CHECK(data.empty());
    late(0, PrinterFileMetadata{});
    pump_events();
    CHECK(calls == 1);
    CHECK(result == PrinterFileSystem::ERROR_CANCEL);
}

TEST_CASE_METHOD(PrinterFileSystemFixture, "Printer file system refuses an invalid model fetch", "[PrinterFileSystem]")
{
    connect();
    list(PrinterFileSystem::F_MODEL);
    CHECK_FALSE(fs->FetchModel(99, [](int, std::string const &) {}));
    CHECK_FALSE(fs->FetchModel(static_cast<size_t>(-1), [](int, std::string const &) {}));
}

TEST_CASE("An OPCP printer is offered to print only G-code, plain or sliced in a .gcode.3mf", "[PrinterFileSystem]")
{
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Cube.gcode"));
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Vase.GCODE.3MF"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("Project.3mf"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("notes.txt"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("gcode"));
}

TEST_CASE("A folder of the model view lies inside the one above it, and folders come before files", "[PrinterFileSystem]")
{
    CHECK(PrinterFileSystem::ParentDirectory("archive/2026") == "archive");
    CHECK(PrinterFileSystem::ParentDirectory("archive") == "");
    CHECK(PrinterFileSystem::ParentDirectory("") == "");
    CHECK(PrinterFileSystem::JoinPath("", "archive") == "archive");
    CHECK(PrinterFileSystem::JoinPath("archive", "2026") == "archive/2026");

    PrinterFileSystem::File old_folder{"archive", "archive", 100};
    old_folder.is_dir = true;
    PrinterFileSystem::File new_file{"Cube.gcode", "Cube.gcode", 900};
    PrinterFileSystem::File old_file{"Vase.gcode", "Vase.gcode", 200};
    CHECK(old_folder < new_file);
    CHECK_FALSE(new_file < old_folder);
    CHECK(new_file < old_file);
}
