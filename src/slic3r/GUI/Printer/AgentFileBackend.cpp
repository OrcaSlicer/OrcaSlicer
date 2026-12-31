#include "IPrinterFileBackend.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/AgentResult.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

struct OwnedPreview
{
    files::Preview::Kind              kind = files::Preview::Kind::Missing;
    std::string                       name;
    std::string                       path;
    std::string                       mime;
    std::string                       bytes;
    std::optional<files::CardMetadata> metadata;
};

struct OwnedModel
{
    std::string                       bytes;
    std::optional<files::CardMetadata> metadata;
};

struct OwnedDownload
{
    std::int64_t                   offset = 0;
    std::int64_t                   total  = 0;
    std::string                    bytes;
    std::optional<std::string>     checksum;
    bool                           checksum_error = false;
};

using OwnedBody = std::variant<std::monostate,
                               files::Listing,
                               OwnedPreview,
                               OwnedModel,
                               OwnedDownload,
                               files::UploadReady,
                               files::StorageList,
                               files::Cancelled>;

struct OwnedReply
{
    files::Header header{};
    OwnedBody     body;
};

struct State
{
    struct File
    {
        PrinterFileRoot root = PrinterFileRoot::GCodes;
        std::uint64_t   size = 0;
    };

    std::string                             dev_id;
    std::shared_ptr<IPrinterFileOperations> agent;

    std::mutex                  mutex;
    std::deque<OwnedReply>      replies;
    std::set<files::RequestId>  cancelled;
    std::map<std::string, File> files;
    bool                        closed = false;

    void reply(files::RequestId sequence, int result, OwnedBody body)
    {
        OwnedReply owned;
        owned.header.sequence = sequence;
        owned.header.result   = result;
        owned.body            = std::move(body);
        std::lock_guard<std::mutex> lock(mutex);
        if (!closed)
            replies.push_back(std::move(owned));
    }

    bool stopped(files::RequestId sequence)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return closed || cancelled.count(sequence) > 0;
    }

    File find(const std::string& path)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = files.find(path);
        return it == files.end() ? File{} : it->second;
    }
};

using StatePtr = std::shared_ptr<State>;
using Once     = std::shared_ptr<std::atomic_bool>;

Once make_once() { return std::make_shared<std::atomic_bool>(false); }

class Md5
{
public:
    Md5() : m_ctx(EVP_MD_CTX_new()) { EVP_DigestInit_ex(m_ctx, EVP_md5(), nullptr); }
    ~Md5() { EVP_MD_CTX_free(m_ctx); }
    Md5(const Md5&)            = delete;
    Md5& operator=(const Md5&) = delete;

    void add(const std::string& bytes) { EVP_DigestUpdate(m_ctx, bytes.data(), bytes.size()); }
    std::string hex()
    {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int  length = 0;
        EVP_DigestFinal_ex(m_ctx, digest, &length);
        static const char digits[] = "0123456789abcdef";
        std::string       text;
        for (unsigned int i = 0; i < length; ++i) {
            text += digits[digest[i] >> 4];
            text += digits[digest[i] & 15];
        }
        return text;
    }

private:
    EVP_MD_CTX* m_ctx;
};

char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : char(c);
}

bool iends_with(const std::string& text, const char* suffix)
{
    const std::size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (std::size_t i = 0; i < n; ++i)
        if (ascii_lower(static_cast<unsigned char>(text[text.size() - n + i])) !=
            ascii_lower(static_cast<unsigned char>(suffix[i])))
            return false;
    return true;
}

// G-code, projects and the directories that hold them in `gcodes`; every file in `timelapse`, whose
// listing holds only the videos.
bool is_listed(PrinterFileRoot root, const PrinterFileEntry& entry)
{
    if (root == PrinterFileRoot::Timelapse)
        return !entry.is_dir;
    return entry.is_dir || iends_with(entry.path, ".gcode") || iends_with(entry.path, ".3mf");
}

std::string image_type(const std::string& image)
{
    if (image.size() >= 4 && std::memcmp(image.data(), "\x89PNG", 4) == 0)
        return "image/png";
    if (image.size() >= 2 && static_cast<unsigned char>(image[0]) == 0xFF &&
        static_cast<unsigned char>(image[1]) == 0xD8)
        return "image/jpeg";
    return {};
}

std::string_view owned_view(const std::string& bytes)
{
    return bytes.empty() ? std::string_view("", 0) : std::string_view(bytes.data(), bytes.size());
}

OwnedPreview missing_preview(const std::string& path = {})
{
    OwnedPreview preview;
    preview.kind = files::Preview::Kind::Missing;
    preview.path = path;
    return preview;
}

OwnedPreview picture_preview(const std::string& path, std::string image)
{
    OwnedPreview preview;
    preview.path = path;
    if (image.empty()) {
        preview.kind = files::Preview::Kind::Missing;
        return preview;
    }
    preview.kind  = files::Preview::Kind::Image;
    preview.bytes = std::move(image);
    preview.mime  = image_type(preview.bytes);
    if (preview.mime.empty())
        preview.mime = "image/jpeg";
    return preview;
}

OwnedPreview metadata_preview(const std::string& path, const PrinterFileMetadata& meta)
{
    OwnedPreview preview;
    preview.kind = files::Preview::Kind::Metadata;
    preview.path = path;
    preview.mime = "application/json";
    files::CardMetadata card;
    card.estimated_time  = meta.estimated_time;
    card.filament_weight = meta.filament_weight;
    preview.metadata = card;
    return preview;
}

// Listing

struct ListingAccum
{
    std::vector<PrinterFileEntry> entries;
    std::set<std::string>         paths;
};

constexpr std::size_t MAX_LISTED_ENTRIES = 5000;

void answer_listing(const StatePtr& state, files::RequestId sequence, PrinterFileRoot root,
                    const std::vector<PrinterFileEntry>& entries, bool truncated)
{
    files::Listing listing;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        auto it = state->files.begin();
        while (it != state->files.end()) {
            if (it->second.root == root)
                it = state->files.erase(it);
            else
                ++it;
        }
        for (const PrinterFileEntry& entry : entries) {
            if (!is_listed(root, entry))
                continue;
            if (!entry.is_dir) {
                State::File file;
                file.root = root;
                file.size = entry.size;
                state->files[entry.path] = file;
            }
            PrinterFileEntry listed = entry;
            // The baseline wire decoder read `time` through JSON int before storing time_t.
            listed.modified = static_cast<int>(entry.modified);
            listing.files.push_back(std::move(listed));
        }
    }
    listing.truncated = truncated;
    state->reply(sequence, files::SUCCESS, OwnedBody{std::move(listing)});
}

void list_page(const StatePtr& state, files::RequestId sequence, PrinterFileRoot root, const std::string& path,
               const std::shared_ptr<ListingAccum>& listing, std::size_t offset)
{
    const Once once = make_once();
    const int  sent = state->agent->list_printer_files(state->dev_id, root, path, offset,
        [state, sequence, root, path, listing, offset, once](int result, std::vector<PrinterFileEntry> page, bool truncated) {
            if (once->exchange(true) || state->stopped(sequence))
                return;
            if (result != 0) {
                if (offset == 0)
                    state->reply(sequence, files::ERROR_PIPE, OwnedBody{files::Listing{}});
                else
                    answer_listing(state, sequence, root, listing->entries, true);
                return;
            }
            const std::size_t page_size = page.size();
            const std::size_t before    = listing->entries.size();
            for (PrinterFileEntry& entry : page)
                if (listing->paths.insert(entry.path).second)
                    listing->entries.push_back(std::move(entry));
            if (truncated && listing->entries.size() > before && listing->entries.size() < MAX_LISTED_ENTRIES) {
                list_page(state, sequence, root, path, listing, offset + page_size);
                return;
            }
            answer_listing(state, sequence, root, listing->entries, truncated);
        }).native_code;
    if (sent != 0 && !once->exchange(true)) {
        if (offset == 0)
            state->reply(sequence, files::ERROR_PIPE, OwnedBody{files::Listing{}});
        else
            answer_listing(state, sequence, root, listing->entries, true);
    }
}

void dispatch_list(const StatePtr& state, files::RequestId sequence, const files::List& request)
{
    if (request.type == files::FileType::Video) {
        files::Listing listing;
        state->reply(sequence, files::SUCCESS, OwnedBody{std::move(listing)});
        return;
    }
    const PrinterFileRoot root = request.type == files::FileType::Timelapse ? PrinterFileRoot::Timelapse : PrinterFileRoot::GCodes;
    const std::string     path = root == PrinterFileRoot::GCodes ? request.directory : std::string();
    list_page(state, sequence, root, path, std::make_shared<ListingAccum>(), 0);
}

// Pictures

void answer_pictures(const StatePtr& state, files::RequestId sequence,
                     const std::shared_ptr<const std::vector<files::Picture>>& items, std::size_t index);

void dispatch_pictures(const StatePtr& state, files::RequestId sequence, const files::Pictures& request)
{
    if (request.items.empty() || request.items.front().key.empty()) {
        state->reply(sequence, files::SUCCESS, OwnedBody{missing_preview()});
        return;
    }
    auto items = std::make_shared<const std::vector<files::Picture>>(request.items);
    answer_pictures(state, sequence, items, 0);
}

void answer_pictures(const StatePtr& state, files::RequestId sequence,
                     const std::shared_ptr<const std::vector<files::Picture>>& items, std::size_t index)
{
    if (state->stopped(sequence))
        return;
    const files::Picture& item = (*items)[index];
    if (item.key != "thumbnail") {
        const bool last = index + 1 == items->size();
        state->reply(sequence, last ? files::SUCCESS : files::CONTINUE,
                     OwnedBody{missing_preview(item.file.path)});
        if (!last)
            answer_pictures(state, sequence, items, index + 1);
        return;
    }

    const std::string path = item.file.path;
    const Once        once = make_once();
    auto complete = [state, sequence, items, index, path, once](int result, std::string image) {
        if (once->exchange(true))
            return;
        const bool last = index + 1 == items->size();
        state->reply(sequence, last ? files::SUCCESS : files::CONTINUE,
                     OwnedBody{result == 0 ? picture_preview(path, std::move(image)) : missing_preview(path)});
        if (!last)
            answer_pictures(state, sequence, items, index + 1);
    };
    const PrinterFileRoot root = state->find(path).root;
    const int sent = state->agent->get_printer_file_thumbnail(state->dev_id, root, path,
        [complete](int result, std::string image) { complete(result, std::move(image)); }).native_code;
    if (sent != 0)
        complete(sent, std::string());
}

// Metadata

constexpr int ZIP_METADATA_DEFERRED_ATTEMPTS = 8;

struct ZipMetadata
{
    files::Strings                               files;
    std::map<std::string, PrinterFileMetadataEntry> done;
    int                                          attempts = 0;
};

void request_zip_metadata(const StatePtr& state, files::RequestId sequence, const std::shared_ptr<ZipMetadata>& metadata,
                          const std::shared_ptr<files::Strings>& pending);

void answer_zip_metadata(const StatePtr& state, files::RequestId sequence, const std::shared_ptr<ZipMetadata>& metadata)
{
    if (state->stopped(sequence))
        return;
    for (std::size_t i = 0; i < metadata->files.size(); ++i) {
        const std::string& file = metadata->files[i];
        OwnedPreview       preview;
        preview.path = file;
        const auto it = metadata->done.find(file);
        if (it != metadata->done.end() && it->second.result == 0) {
            preview = metadata_preview(file, it->second.meta);
        } else {
            preview.kind = files::Preview::Kind::Missing;
        }
        const bool last = i + 1 == metadata->files.size();
        state->reply(sequence, last ? files::SUCCESS : files::CONTINUE, OwnedBody{std::move(preview)});
    }
}

void request_zip_metadata(const StatePtr& state, files::RequestId sequence, const std::shared_ptr<ZipMetadata>& metadata,
                          const std::shared_ptr<files::Strings>& pending)
{
    if (pending->empty() || state->stopped(sequence)) {
        answer_zip_metadata(state, sequence, metadata);
        return;
    }
    const Once once = make_once();
    auto finish = [state, sequence, metadata, pending, once](const PrinterFileMetadataBatch& outcome) {
        if (once->exchange(true))
            return;
        if (state->stopped(sequence))
            return;
        for (const PrinterFileMetadataEntry& entry : outcome.results)
            if (std::find(metadata->files.begin(), metadata->files.end(), entry.path) != metadata->files.end())
                metadata->done.emplace(entry.path, entry);
        files::Strings deferred;
        for (const std::string& path : outcome.deferred)
            if (metadata->done.count(path) == 0 &&
                std::find(deferred.begin(), deferred.end(), path) == deferred.end())
                deferred.push_back(path);
        if (!deferred.empty() && ++metadata->attempts < ZIP_METADATA_DEFERRED_ATTEMPTS)
            request_zip_metadata(state, sequence, metadata,
                                 std::make_shared<files::Strings>(std::move(deferred)));
        else
            answer_zip_metadata(state, sequence, metadata);
    };
    const int sent = state->agent->get_printer_file_metadata_batch(state->dev_id, PrinterFileRoot::GCodes, *pending, finish).native_code;
    if (sent != 0) {
        PrinterFileMetadataBatch outcome;
        outcome.request_result = files::ERROR_PIPE;
        finish(outcome);
    }
}

void answer_metadata_part(const StatePtr& state, files::RequestId sequence,
                          const std::shared_ptr<files::Strings>& files, std::size_t index);

void dispatch_metadata(const StatePtr& state, files::RequestId sequence, const files::Metadata& request)
{
    files::Strings unique;
    for (const std::string& path : request.paths)
        if (std::find(unique.begin(), unique.end(), path) == unique.end())
            unique.push_back(path);
    if (unique.empty()) {
        state->reply(sequence, files::SUCCESS, OwnedBody{missing_preview()});
        return;
    }
    auto files = std::make_shared<files::Strings>(std::move(unique));
    if (files->size() > 1 && state->agent->supports_files_batch(state->dev_id)) {
        auto metadata = std::make_shared<ZipMetadata>();
        metadata->files = *files;
        request_zip_metadata(state, sequence, metadata, files);
        return;
    }
    answer_metadata_part(state, sequence, files, 0);
}

void answer_metadata_part(const StatePtr& state, files::RequestId sequence,
                          const std::shared_ptr<files::Strings>& files, std::size_t index)
{
    if (state->stopped(sequence))
        return;
    const std::string path = (*files)[index];
    const Once        once = make_once();
    auto finish = [state, sequence, files, index, path, once](int result, PrinterFileMetadata meta) {
        if (once->exchange(true))
            return;
        const bool last = index + 1 == files->size();
        state->reply(sequence, last ? files::SUCCESS : files::CONTINUE,
                     OwnedBody{result == 0 ? metadata_preview(path, meta) : missing_preview(path)});
        if (!last)
            answer_metadata_part(state, sequence, files, index + 1);
    };
    const int sent = state->agent->get_printer_file_metadata(state->dev_id, path,
        [finish](int result, PrinterFileMetadata meta) { finish(result, std::move(meta)); }).native_code;
    if (sent != 0)
        finish(sent, PrinterFileMetadata{});
}

// Fetch model (metadata only)

void dispatch_fetch_model(const StatePtr& state, files::RequestId sequence, const std::string& path)
{
    if (state->stopped(sequence))
        return;
    const Once once = make_once();
    auto finish = [state, sequence, once](int result, PrinterFileMetadata meta) {
        if (once->exchange(true))
            return;
        OwnedModel model;
        if (result == 0) {
            files::CardMetadata card;
            card.estimated_time  = meta.estimated_time;
            card.filament_weight = meta.filament_weight;
            model.metadata       = card;
        }
        state->reply(sequence, files::SUCCESS, OwnedBody{std::move(model)});
    };
    const int sent = state->agent->get_printer_file_metadata(state->dev_id, path,
        [finish](int result, PrinterFileMetadata meta) { finish(result, std::move(meta)); }).native_code;
    if (sent != 0)
        finish(sent, PrinterFileMetadata{});
}

// Download

void dispatch_download(const StatePtr& state, files::RequestId sequence, const files::Download& request)
{
    const std::string  path = request.file.path;
    const State::File  file = state->find(path);
    struct Progress
    {
        Md5                                                    md5;
        std::optional<std::pair<std::uint64_t, std::string>>   held;
    };
    auto progress = std::make_shared<Progress>();
    auto chunk    = [state, sequence, progress, total = file.size](std::uint64_t offset, std::string bytes) {
        if (state->stopped(sequence))
            return false;
        if (bytes.empty())
            return true; // only asked whether to go on
        progress->md5.add(bytes);
        if (progress->held) {
            const auto& [held_offset, held_bytes] = *progress->held;
            OwnedDownload chunk;
            chunk.offset = static_cast<std::int64_t>(held_offset);
            chunk.total  = static_cast<std::int64_t>(total);
            chunk.bytes  = held_bytes;
            // Match the synthetic reply path: a chunk that already reaches the listed total
            // has no file_md5 in its intermediate frame.
            if (static_cast<std::int64_t>(held_offset) + static_cast<std::int64_t>(held_bytes.size()) >=
                static_cast<std::int64_t>(total))
                chunk.checksum_error = true;
            state->reply(sequence, files::CONTINUE, OwnedBody{std::move(chunk)});
        }
        progress->held.emplace(offset, std::move(bytes));
        return true;
    };
    const Once once = make_once();
    auto done = [state, sequence, progress, once](int result) {
        if (once->exchange(true) || state->stopped(sequence))
            return;
        if (result != 0) {
            OwnedDownload chunk;
            state->reply(sequence, result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED ? files::PRINTER_UPDATE_REQUIRED : files::ERROR_PIPE,
                         OwnedBody{std::move(chunk)});
            return;
        }
        if (!progress->held)
            progress->held.emplace(0, std::string()); // an empty file
        const auto& [offset, bytes] = *progress->held;
        OwnedDownload chunk;
        chunk.offset   = static_cast<std::int64_t>(offset);
        chunk.total    = static_cast<std::int64_t>(offset + bytes.size());
        chunk.bytes    = bytes;
        chunk.checksum = progress->md5.hex();
        state->reply(sequence, files::SUCCESS, OwnedBody{std::move(chunk)});
    };
    const int sent = state->agent->read_printer_file(state->dev_id, file.root, path, file.size, chunk,
        [done](int result) { done(result); }).native_code;
    if (sent != 0)
        done(files::ERROR_PIPE);
}

// Delete

using DeleteGroup = std::pair<PrinterFileRoot, files::Strings>;

struct DeleteBatch
{
    StatePtr                  state;
    files::RequestId          sequence = 0;
    std::vector<DeleteGroup>  groups;
};

void delete_next_group(const std::shared_ptr<DeleteBatch>& batch, std::size_t index, int failure);

void delete_files_batched(const StatePtr& state, files::RequestId sequence,
                          const std::shared_ptr<files::Strings>& paths)
{
    auto batch = std::make_shared<DeleteBatch>();
    batch->state    = state;
    batch->sequence = sequence;
    for (const std::string& path : *paths) {
        const PrinterFileRoot root = state->find(path).root;
        auto it = std::find_if(batch->groups.begin(), batch->groups.end(),
                               [root](const DeleteGroup& group) { return group.first == root; });
        if (it == batch->groups.end())
            batch->groups.push_back({root, {path}});
        else
            it->second.push_back(path);
    }
    delete_next_group(batch, 0, files::SUCCESS);
}

void delete_next_group(const std::shared_ptr<DeleteBatch>& batch, std::size_t index, int failure)
{
    if (index == batch->groups.size() || batch->state->stopped(batch->sequence)) {
        batch->state->reply(batch->sequence, failure, OwnedBody{std::monostate{}});
        return;
    }
    const DeleteGroup& group = batch->groups[index];
    const Once         once  = make_once();
    auto next = [batch, index, failure, once](const PrinterFileDeleteOutcome& outcome) {
        if (once->exchange(true))
            return;
        if (batch->state->stopped(batch->sequence))
            return;
        std::set<std::string> failed(outcome.failed.begin(), outcome.failed.end());
        {
            std::lock_guard<std::mutex> lock(batch->state->mutex);
            for (const std::string& path : batch->groups[index].second)
                if (failed.count(path) == 0)
                    batch->state->files.erase(path);
        }
        const int result = outcome.failed.empty() && outcome.result == 0 ? files::SUCCESS : files::ERROR_PIPE;
        delete_next_group(batch, index + 1, failure ? failure : result);
    };
    const int sent = batch->state->agent->delete_printer_files(batch->state->dev_id, group.first, group.second, next).native_code;
    if (sent != 0) {
        PrinterFileDeleteOutcome outcome;
        outcome.answered = false;
        outcome.result   = files::ERROR_PIPE;
        outcome.failed   = group.second;
        next(outcome);
    }
}

void delete_files_sequential(const StatePtr& state, files::RequestId sequence,
                             const std::shared_ptr<files::Strings>& paths, std::size_t index, int failure);

void dispatch_remove(const StatePtr& state, files::RequestId sequence, const files::Remove& request)
{
    files::Strings paths;
    if (request.by_path)
        paths = request.files;
    if (paths.empty()) {
        state->reply(sequence, files::SUCCESS, OwnedBody{std::monostate{}});
        return;
    }
    auto path_list = std::make_shared<files::Strings>(std::move(paths));
    if (path_list->size() > 1 && state->agent->supports_files_batch(state->dev_id))
        delete_files_batched(state, sequence, path_list);
    else
        delete_files_sequential(state, sequence, path_list, 0, files::SUCCESS);
}

void delete_files_sequential(const StatePtr& state, files::RequestId sequence,
                             const std::shared_ptr<files::Strings>& paths, std::size_t index, int failure)
{
    if (index == paths->size() || state->stopped(sequence)) {
        state->reply(sequence, failure, OwnedBody{std::monostate{}});
        return;
    }
    const std::string path = (*paths)[index];
    const Once        once = make_once();
    auto next = [state, sequence, paths, index, failure, once](int result) {
        if (once->exchange(true))
            return;
        if (result == 0) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->files.erase((*paths)[index]);
        }
        delete_files_sequential(state, sequence, paths, index + 1,
                                failure ? failure : result == 0 ? files::SUCCESS : files::ERROR_PIPE);
    };
    const PrinterFileRoot root = state->find(path).root;
    const int sent = state->agent->delete_printer_file(state->dev_id, root, path,
        [next](int result) { next(result); }).native_code;
    if (sent != 0)
        next(sent);
}

// Cancel

void dispatch_cancel(const StatePtr& state, files::RequestId sequence, const files::Cancel& request)
{
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        for (files::RequestId task : request.tasks)
            state->cancelled.insert(task);
    }
    files::Cancelled cancelled;
    cancelled.tasks = request.tasks;
    state->reply(sequence, files::SUCCESS, OwnedBody{std::move(cancelled)});
}

// Upload and media ability are not served by the file agent interface.

void dispatch_upload_unsupported(const StatePtr& state, files::RequestId sequence)
{
    files::UploadReady ready{0, 0};
    state->reply(sequence, files::API_VERSION_UNSUPPORT, OwnedBody{std::move(ready)});
}

void dispatch_ability_unsupported(const StatePtr& state, files::RequestId sequence)
{
    files::StorageList list;
    state->reply(sequence, files::API_VERSION_UNSUPPORT, OwnedBody{std::move(list)});
}

class AgentFileBackend final : public IPrinterFileBackend
{
public:
    explicit AgentFileBackend(files::ResolveFiles resolve) : m_resolve(std::move(resolve)) {}
    ~AgentFileBackend() override { close(); }

    int open(const std::string& target) override
    {
        std::shared_ptr<IPrinterFileOperations> agent = m_resolve ? m_resolve() : nullptr;
        close();
        if (!agent)
            return -1;
        auto state = std::make_shared<State>();
        state->dev_id = target;
        state->agent  = std::move(agent);
        m_state       = std::move(state);
        return 0;
    }

    int start() override { return 0; }

    void close() noexcept override
    {
        const auto state = m_state;
        if (state) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->closed = true;
            state->replies.clear();
        }
        m_state       = nullptr;
        m_current     = OwnedReply{};
        m_has_current = false;
    }

    files::Prepared prepare(files::RequestId id, files::Request request) const override
    {
        return std::visit([this, id](const auto& req) -> files::Prepared {
            using T = std::decay_t<decltype(req)>;
            if constexpr (std::is_same_v<T, files::List>)
                return prepare_list(id, req);
            else if constexpr (std::is_same_v<T, files::Pictures>)
                return prepare_pictures(id, req);
            else if constexpr (std::is_same_v<T, files::Metadata>)
                return prepare_metadata(id, req);
            else if constexpr (std::is_same_v<T, files::FetchModel>)
                return prepare_model(id, req);
            else if constexpr (std::is_same_v<T, files::Download>)
                return prepare_download(id, req);
            else if constexpr (std::is_same_v<T, files::Remove>)
                return prepare_remove(id, req);
            else if constexpr (std::is_same_v<T, files::BeginUpload>)
                return prepare_upload(id);
            else if constexpr (std::is_same_v<T, files::UploadChunk>)
                return prepare_chunk(id);
            else if constexpr (std::is_same_v<T, files::MediaAbility>)
                return prepare_ability(id);
            else
                return prepare_cancel(id, req);
        }, request);
    }

    files::Outgoing raw_outgoing(std::string message) const override
    {
        (void) message;
        files::Outgoing outgoing;
        outgoing.trace = []() {};
        outgoing.send  = []() -> int { return 0; };
        return outgoing;
    }

    int read() override
    {
        const auto state = m_state;
        if (!state)
            return IPrinterFileBackend::would_block;
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->closed || state->replies.empty())
            return IPrinterFileBackend::would_block;
        m_current = std::move(state->replies.front());
        state->replies.pop_front();
        m_has_current = true;
        return 0;
    }

    bool decode_header(files::Header& header) override
    {
        if (!m_has_current)
            return false;
        header = m_current.header;
        return true;
    }

private:
    files::Prepared make_prepared(files::RequestId id, std::function<void(const StatePtr&)> dispatch) const
    {
        files::Prepared prepared;
        prepared.outgoing.trace = []() {};
        prepared.outgoing.send  = [this, id, dispatch = std::move(dispatch)]() -> int {
            const StatePtr state = m_state;
            if (!state)
                return 0;
            try {
                dispatch(state);
            } catch (...) {
                state->reply(id, files::ERROR_JSON, OwnedBody{std::monostate{}});
            }
            return 0;
        };
        prepared.unpack = [this]() -> files::Body { return unpack_current(); };
        return prepared;
    }

    files::Body unpack_current() const
    {
        return std::visit([](const auto& value) -> files::Body {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, std::monostate>) {
                return files::Body{std::monostate{}};
            } else if constexpr (std::is_same_v<T, files::Listing>) {
                return files::Body{value};
            } else if constexpr (std::is_same_v<T, OwnedPreview>) {
                files::Preview preview{};
                preview.kind     = value.kind;
                preview.name     = value.name;
                preview.path     = value.path;
                preview.mime     = value.mime;
                preview.bytes    = owned_view(value.bytes);
                preview.metadata = value.metadata;
                return files::Body{preview};
            } else if constexpr (std::is_same_v<T, OwnedModel>) {
                files::ModelData data;
                data.bytes    = owned_view(value.bytes);
                data.metadata = value.metadata;
                return files::Body{data};
            } else if constexpr (std::is_same_v<T, OwnedDownload>) {
                files::DownloadChunk chunk;
                chunk.offset         = value.offset;
                chunk.total          = value.total;
                chunk.bytes          = owned_view(value.bytes);
                chunk.checksum       = value.checksum;
                chunk.checksum_error = value.checksum_error;
                return files::Body{chunk};
            } else if constexpr (std::is_same_v<T, files::UploadReady>) {
                return files::Body{value};
            } else if constexpr (std::is_same_v<T, files::StorageList>) {
                return files::Body{value};
            } else {
                return files::Body{value};
            }
        }, m_current.body);
    }

    files::Prepared prepare_list(files::RequestId id, const files::List& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_list(state, id, request); });
    }

    files::Prepared prepare_pictures(files::RequestId id, const files::Pictures& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_pictures(state, id, request); });
    }

    files::Prepared prepare_metadata(files::RequestId id, const files::Metadata& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_metadata(state, id, request); });
    }

    files::Prepared prepare_model(files::RequestId id, const files::FetchModel& request) const
    {
        const std::string path = request.path;
        return make_prepared(id, [id, path](const StatePtr& state) { dispatch_fetch_model(state, id, path); });
    }

    files::Prepared prepare_download(files::RequestId id, const files::Download& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_download(state, id, request); });
    }

    files::Prepared prepare_remove(files::RequestId id, const files::Remove& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_remove(state, id, request); });
    }

    files::Prepared prepare_upload(files::RequestId id) const
    {
        return make_prepared(id, [id](const StatePtr& state) { dispatch_upload_unsupported(state, id); });
    }

    files::Prepared prepare_chunk(files::RequestId id) const
    {
        return make_prepared(id, [id](const StatePtr& state) { dispatch_upload_unsupported(state, id); });
    }

    files::Prepared prepare_ability(files::RequestId id) const
    {
        return make_prepared(id, [id](const StatePtr& state) { dispatch_ability_unsupported(state, id); });
    }

    files::Prepared prepare_cancel(files::RequestId id, const files::Cancel& request) const
    {
        return make_prepared(id, [id, request](const StatePtr& state) { dispatch_cancel(state, id, request); });
    }

    files::ResolveFiles m_resolve;
    StatePtr           m_state;
    OwnedReply         m_current;
    bool               m_has_current = false;
};

} // namespace

std::unique_ptr<IPrinterFileBackend> make_agent_file_backend(files::ResolveFiles resolve)
{
    return std::make_unique<AgentFileBackend>(std::move(resolve));
}

}} // namespace Slic3r::GUI
