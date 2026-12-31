#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <slic3r/GUI/Printer/IPrinterFileBackend.hpp>
#include <slic3r/GUI/Printer/PrinterFileSystem.h>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/AgentResult.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;
namespace files = Slic3r::GUI::files;

namespace {

PrinterFileEntry entry(std::string path, std::uint64_t size, std::int64_t modified)
{
    PrinterFileEntry file;
    const auto      slash = path.rfind('/');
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

std::string copy_bytes(std::string_view bytes)
{
    return bytes.empty() ? std::string() : std::string(bytes.data(), bytes.size());
}

class FakeFileOperations final : public IPrinterFileOperations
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
        PrinterFileRoot          root;
        std::vector<std::string> paths;
    };

    std::vector<PrinterFileEntry>                        gcodes;
    std::vector<PrinterFileEntry>                        timelapse;
    std::map<std::string, std::vector<PrinterFileEntry>> folders;

    // Listing
    bool                                               refuse = false;
    std::size_t                                        page = 0;
    bool                                               ignore_offset = false;
    std::size_t                                        overlap = 0;
    std::size_t                                        fail_from = static_cast<std::size_t>(-1);
    int                                                list_return = 0;
    bool                                               list_defer = false;
    PrinterFileListFn                                  pending_list;
    bool                                               truncated = false;
    std::vector<std::size_t>                           offsets;
    std::vector<std::pair<PrinterFileRoot, std::string>> listed;
    std::string                                        last_dev_id;

    // Pictures
    std::map<std::string, std::string> pictures;
    std::map<std::string, int>         picture_results;
    int                                thumbnail_return = 0;
    bool                               thumbnail_invoke = true;
    std::vector<PrinterFileRoot>       picture_roots;
    std::vector<std::string>           picture_paths;

    // Download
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

    PrinterFileListFn take_list_callback() { return std::move(pending_list); }
    PrinterFileChunkFn take_chunk_callback() { return std::move(pending_chunk); }
    PrinterFileReadFn take_done_callback() { return std::move(pending_done); }
    void clear_deferred()
    {
        pending_list  = {};
        pending_chunk = {};
        pending_done  = {};
    }

    // Metadata
    PrinterFileMetadata                                  meta;
    std::map<std::string, PrinterFileMetadata>           metadata_by_path;
    std::map<std::string, int>                           metadata_result_by_path;
    bool                                                 metadata_invoke = true;
    bool                                                 metadata_batch_invoke = true;
    bool                                                 metadata_batch_defer_all = false;
    std::vector<std::string>                             metadata_batch_deferred;
    std::vector<PrinterFileMetadataEntry>                metadata_batch_extra_results;
    int                                                  metadata_return = 0;
    int                                                  metadata_batch_return = 0;
    std::vector<std::string>                             metadata_paths;
    std::vector<MetadataBatchCall>                       metadata_batch_calls;

    // Delete
    bool                                               batch = false;
    int                                                delete_return = 0;
    bool                                               delete_invoke = true;
    std::map<std::string, int>                         delete_results;
    int                                                delete_batch_return = 0;
    bool                                               delete_batch_dispatch_fail = false;
    std::vector<std::string>                           delete_batch_failed;
    std::vector<std::pair<PrinterFileRoot, std::string>> deleted;
    std::vector<DeleteBatchCall>                       delete_batches;

    AgentResult list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::size_t offset,
                           PrinterFileListFn callback) override
    {
        last_dev_id = dev_id;
        if (refuse)
            return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        listed.emplace_back(root, path);
        offsets.push_back(offset);
        if (list_defer) {
            pending_list = std::move(callback);
            return agent_result_from_code(list_return);
        }
        const std::vector<PrinterFileEntry>& all = entries(root, path);
        if (offset >= fail_from) {
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, false);
            return agent_result_from_code(list_return);
        }
        if (page == 0) {
            callback(0, all, truncated);
            return agent_result_from_code(list_return);
        }
        std::size_t from = ignore_offset ? 0 : std::min(offset, all.size());
        if (overlap != 0 && from > 0)
            from = from > overlap ? from - overlap : 0;
        const std::size_t to = std::min(from + page, all.size());
        using Difference     = std::vector<PrinterFileEntry>::difference_type;
        callback(0, std::vector<PrinterFileEntry>(all.begin() + static_cast<Difference>(from), all.begin() + static_cast<Difference>(to)),
                 to < all.size());
        return agent_result_from_code(list_return);
    }

    AgentResult get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                   PrinterFileThumbnailFn callback) override
    {
        last_dev_id = dev_id;
        picture_roots.push_back(root);
        picture_paths.push_back(path);
        int result = 0;
        if (const auto it = picture_results.find(path); it != picture_results.end())
            result = it->second;
        std::string image;
        if (result == 0) {
            if (const auto it = pictures.find(path); it != pictures.end())
                image = it->second;
        }
        if (thumbnail_invoke)
            callback(result, std::move(image));
        return agent_result_from_code(thumbnail_return);
    }

    AgentResult read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path, std::uint64_t size,
                          PrinterFileChunkFn chunk, PrinterFileReadFn done) override
    {
        last_dev_id = dev_id;
        read_sizes.push_back(size);
        reads.emplace_back(root, path);
        if (read_defer) {
            pending_chunk = std::move(chunk);
            pending_done  = std::move(done);
            return agent_result_from_code(read_return);
        }
        if (!read_invoke)
            return agent_result_from_code(read_return);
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
                return agent_result_from_code(read_return);
            }
        }
        int result = 0;
        if (const auto r = read_done_results.find(path); r != read_done_results.end())
            result = r->second;
        done(result);
        return agent_result_from_code(read_return);
    }

    AgentResult delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                            PrinterFileDeleteFn callback) override
    {
        last_dev_id = dev_id;
        deleted.emplace_back(root, path);
        if (!delete_invoke)
            return agent_result_from_code(delete_return);
        int result = 0;
        if (const auto it = delete_results.find(path); it != delete_results.end())
            result = it->second;
        callback(result);
        return agent_result_from_code(delete_return);
    }

    bool supports_files_batch(const std::string&) const override { return batch; }

    AgentResult delete_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                             PrinterFileDeleteBatchFn callback) override
    {
        last_dev_id = dev_id;
        delete_batches.push_back(DeleteBatchCall{root, paths});
        if (delete_batch_dispatch_fail)
            return agent_result_from_code(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        PrinterFileDeleteOutcome outcome;
        outcome.answered = true;
        outcome.result   = 0;
        for (const std::string& path : paths)
            if (std::find(delete_batch_failed.begin(), delete_batch_failed.end(), path) != delete_batch_failed.end())
                outcome.failed.push_back(path);
        if (!outcome.failed.empty()) {
            outcome.result = -1;
            outcome.reason = "refused";
        }
        callback(outcome);
        return agent_result_from_code(delete_batch_return);
    }

    AgentResult get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                  PrinterFileMetadataFn callback) override
    {
        last_dev_id = dev_id;
        metadata_paths.push_back(path);
        int result = 0;
        if (const auto it = metadata_result_by_path.find(path); it != metadata_result_by_path.end())
            result = it->second;
        if (metadata_invoke)
            callback(result, metadata_for(path));
        return agent_result_from_code(metadata_return);
    }

    AgentResult get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root, const std::vector<std::string>& paths,
                                        PrinterFileMetadataBatchFn callback) override
    {
        last_dev_id = dev_id;
        metadata_batch_calls.push_back(MetadataBatchCall{dev_id, root, paths});
        PrinterFileMetadataBatch outcome;
        for (const std::string& path : paths) {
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
        return agent_result_from_code(metadata_batch_return);
    }

private:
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

struct Reply
{
    files::Header header;
    files::Body   body;

    Reply(files::Header h, files::Body b) : header(h), body(std::move(b)) {}
};

std::optional<Reply> read_reply(IPrinterFileBackend& backend, files::Unpack const& unpack)
{
    const int n = backend.read();
    if (n == IPrinterFileBackend::would_block)
        return std::nullopt;
    REQUIRE(n == 0);
    files::Header header{};
    REQUIRE(backend.decode_header(header));
    return Reply(header, unpack());
}

struct Resolver
{
    std::shared_ptr<FakeFileOperations> agent;
    int                                 calls = 0;
};

struct Rig
{
    std::shared_ptr<Resolver>           resolver = std::make_shared<Resolver>();
    std::shared_ptr<FakeFileOperations> agent    = std::make_shared<FakeFileOperations>();
    std::unique_ptr<IPrinterFileBackend> backend;

    ~Rig()
    {
        if (agent)
            agent->clear_deferred();
    }

    Rig()
    {
        resolver->agent = agent;
        backend = make_agent_file_backend([resolver = resolver]() -> std::shared_ptr<IPrinterFileOperations> {
            ++resolver->calls;
            return resolver->agent;
        });
        agent->gcodes    = {entry("Cube.gcode", 1000, 1700000000), entry("Vase.gcode.3mf", 2000, 1700000100),
                            entry("notes.txt", 10, 1)};
        agent->timelapse = {entry("video_1.mp4", 10, 1700000200)};
    }

    void open(std::string const& target = "printer-1")
    {
        REQUIRE(backend->open(target) == 0);
        REQUIRE(backend->start() == 0);
    }

    files::Prepared prepare(files::RequestId id, files::Request request)
    {
        files::Prepared prepared = backend->prepare(id, std::move(request));
        REQUIRE(static_cast<bool>(prepared.outgoing.trace));
        REQUIRE(static_cast<bool>(prepared.outgoing.send));
        REQUIRE(static_cast<bool>(prepared.unpack));
        return prepared;
    }

    void transmit(files::Prepared& prepared)
    {
        prepared.outgoing.trace();
        REQUIRE(prepared.outgoing.send() == 0);
    }

    files::Prepared send(files::RequestId id, files::Request request)
    {
        files::Prepared prepared = prepare(id, std::move(request));
        transmit(prepared);
        return prepared;
    }

    std::optional<Reply> receive(files::Unpack const& unpack)
    {
        return read_reply(*backend, unpack);
    }

    std::optional<Reply> request(files::RequestId id, files::Request request)
    {
        files::Prepared prepared = send(id, std::move(request));
        return receive(prepared.unpack);
    }

    void list_both()
    {
        auto model = request(1, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(model.has_value());
        auto video = request(2, files::Request{files::List{files::FileType::Timelapse, "", ""}});
        REQUIRE(video.has_value());
    }
};

} // namespace

TEST_CASE("An agent file backend lists model and timelapse files from their roots", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();

    auto models = rig.request(7, files::Request{files::List{files::FileType::Model, "internal", ""}});
    REQUIRE(models.has_value());
    CHECK(models->header.sequence == 7);
    CHECK(models->header.result == files::SUCCESS);
    const auto& model_listing = std::get<files::Listing>(models->body);
    CHECK_FALSE(model_listing.truncated);
    REQUIRE(model_listing.files.size() == 2);
    CHECK(model_listing.files[0].name == "Cube.gcode");
    CHECK(model_listing.files[0].path == "Cube.gcode");
    CHECK(model_listing.files[0].size == 1000);
    CHECK(model_listing.files[0].modified == 1700000000);
    CHECK_FALSE(model_listing.files[0].is_dir);
    CHECK(model_listing.files[1].name == "Vase.gcode.3mf");
    CHECK(model_listing.files[1].size == 2000);

    auto videos = rig.request(8, files::Request{files::List{files::FileType::Timelapse, "", ""}});
    REQUIRE(videos.has_value());
    CHECK(videos->header.result == files::SUCCESS);
    const auto& video_listing = std::get<files::Listing>(videos->body);
    REQUIRE(video_listing.files.size() == 1);
    CHECK(video_listing.files[0].name == "video_1.mp4");

    auto other = rig.request(9, files::Request{files::List{files::FileType::Video, "", ""}});
    REQUIRE(other.has_value());
    CHECK(other->header.result == files::SUCCESS);
    CHECK(std::get<files::Listing>(other->body).files.empty());
    CHECK(rig.agent->listed == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                   {PrinterFileRoot::GCodes, ""}, {PrinterFileRoot::Timelapse, ""}});
    CHECK(rig.agent->last_dev_id == "printer-1");
}

TEST_CASE("An agent file backend filters listings by root and navigates model folders", "[AgentFileBackend]")
{
    Rig rig;
    rig.agent->gcodes.insert(rig.agent->gcodes.begin(), folder("archive"));
    rig.agent->gcodes.push_back(entry("Model.GCODE", 5, 3));
    rig.agent->gcodes.push_back(entry("Project.3MF", 6, 4));
    rig.agent->folders["archive"] = {folder("archive/2026"), entry("archive/Old.gcode", 30, 1690000100),
                                     entry("archive/notes.txt", 1, 1)};
    rig.agent->timelapse.push_back(folder("thumbs"));
    rig.agent->timelapse.push_back(entry("clip.mp4", 20, 1690000200));
    rig.open();

    auto top = rig.request(60, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(top.has_value());
    const auto& top_listing = std::get<files::Listing>(top->body);
    REQUIRE(top_listing.files.size() == 5);
    CHECK(top_listing.files[0].name == "archive");
    CHECK(top_listing.files[0].is_dir);
    CHECK_FALSE(top_listing.files[1].is_dir);
    CHECK(top_listing.files[1].name == "Cube.gcode");
    CHECK(top_listing.files[2].name == "Vase.gcode.3mf");
    CHECK(top_listing.files[3].name == "Model.GCODE");
    CHECK(top_listing.files[3].path == "Model.GCODE");
    CHECK(top_listing.files[4].name == "Project.3MF");
    CHECK(top_listing.files[4].path == "Project.3MF");

    auto inside = rig.request(61, files::Request{files::List{files::FileType::Model, "", "archive"}});
    REQUIRE(inside.has_value());
    const auto& inside_listing = std::get<files::Listing>(inside->body);
    REQUIRE(inside_listing.files.size() == 2);
    CHECK(inside_listing.files[0].name == "2026");
    CHECK(inside_listing.files[0].path == "archive/2026");
    CHECK(inside_listing.files[0].is_dir);
    CHECK(inside_listing.files[1].name == "Old.gcode");
    CHECK(inside_listing.files[1].path == "archive/Old.gcode");
    CHECK_FALSE(inside_listing.files[1].is_dir);

    auto videos = rig.request(62, files::Request{files::List{files::FileType::Timelapse, "", "archive"}});
    REQUIRE(videos.has_value());
    const auto& video_listing = std::get<files::Listing>(videos->body);
    REQUIRE(video_listing.files.size() == 2);
    CHECK(video_listing.files[0].name == "video_1.mp4");
    CHECK(video_listing.files[1].name == "clip.mp4");
    CHECK(rig.agent->listed == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                   {PrinterFileRoot::GCodes, ""}, {PrinterFileRoot::GCodes, "archive"},
                                   {PrinterFileRoot::Timelapse, ""}});

    rig.agent->contents["archive/Old.gcode"] = "abc";
    auto file = rig.request(63, files::Request{files::Download{{"Old.gcode", "archive/Old.gcode"}}});
    REQUIRE(file.has_value());
    CHECK(file->header.result == files::SUCCESS);
    CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{30});
    const auto& chunk = std::get<files::DownloadChunk>(file->body);
    CHECK(copy_bytes(chunk.bytes) == "abc");
}

TEST_CASE("An agent file backend reports truncated listings", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();

    auto complete = rig.request(4, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(complete.has_value());
    CHECK_FALSE(std::get<files::Listing>(complete->body).truncated);

    rig.agent->truncated = true;
    auto cut = rig.request(5, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(cut.has_value());
    CHECK(std::get<files::Listing>(cut->body).truncated);
}

TEST_CASE("An agent file backend reads a paged directory whole", "[AgentFileBackend]")
{
    Rig rig;
    rig.agent->gcodes = {entry("E.gcode", 1, 5), entry("D.gcode", 1, 4), entry("C.gcode", 1, 3),
                         entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
    rig.agent->page   = 2;
    rig.open();

    auto answer = rig.request(20, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(answer.has_value());
    CHECK(answer->header.result == files::SUCCESS);
    CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 2, 4});
    const auto& listing = std::get<files::Listing>(answer->body);
    REQUIRE(listing.files.size() == 5);
    CHECK(listing.files[0].name == "E.gcode");
    CHECK(listing.files[1].name == "D.gcode");
    CHECK(listing.files[2].name == "C.gcode");
    CHECK(listing.files[3].name == "B.gcode");
    CHECK(listing.files[4].name == "A.gcode");
    CHECK_FALSE(listing.truncated);
}

TEST_CASE("An agent file backend stops listing on repeated, failing, or oversized pages", "[AgentFileBackend]")
{
    SECTION("a printer that ignores the offset is cut short")
    {
        Rig rig;
        rig.agent->gcodes = {entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
        rig.agent->page   = 2;
        rig.agent->ignore_offset = true;
        rig.open();

        auto answer = rig.request(21, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(answer->header.result == files::SUCCESS);
        CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 2});
        const auto& listing = std::get<files::Listing>(answer->body);
        REQUIRE(listing.files.size() == 2);
        CHECK(listing.files[0].name == "C.gcode");
        CHECK(listing.files[1].name == "B.gcode");
        CHECK(listing.truncated);
    }

    SECTION("overlapping pages are deduplicated")
    {
        Rig rig;
        rig.agent->gcodes = {entry("A.gcode", 1, 4), entry("B.gcode", 1, 3), entry("C.gcode", 1, 2),
                             entry("D.gcode", 1, 1)};
        rig.agent->page   = 2;
        rig.agent->overlap = 1;
        rig.open();

        auto answer = rig.request(24, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 2, 4});
        const auto& listing = std::get<files::Listing>(answer->body);
        REQUIRE(listing.files.size() == 4);
        CHECK(listing.files[0].name == "A.gcode");
        CHECK(listing.files[1].name == "B.gcode");
        CHECK(listing.files[2].name == "C.gcode");
        CHECK(listing.files[3].name == "D.gcode");
        CHECK_FALSE(listing.truncated);
    }

    SECTION("a later page that fails keeps the pages read so far and says truncated")
    {
        Rig rig;
        rig.agent->gcodes = {entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
        rig.agent->page   = 2;
        rig.agent->fail_from = 2;
        rig.open();

        auto answer = rig.request(22, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(answer->header.result == files::SUCCESS);
        const auto& listing = std::get<files::Listing>(answer->body);
        REQUIRE(listing.files.size() == 2);
        CHECK(listing.files[0].name == "C.gcode");
        CHECK(listing.files[1].name == "B.gcode");
        CHECK(listing.truncated);
    }

    SECTION("a first page failure answers a failure")
    {
        Rig rig;
        rig.agent->gcodes = {entry("A.gcode", 1, 1)};
        rig.agent->fail_from = 0;
        rig.open();

        auto answer = rig.request(25, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(answer->header.result == files::ERROR_PIPE);
        const auto& listing = std::get<files::Listing>(answer->body);
        CHECK(listing.files.empty());
        CHECK_FALSE(listing.truncated);
    }

    SECTION("a directory past the most a listing reads is cut short")
    {
        Rig rig;
        rig.agent->gcodes.clear();
        for (int i = 0; i < 6000; ++i)
            rig.agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 6000 - i));
        rig.agent->page = 1000;
        rig.open();

        auto answer = rig.request(23, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 1000, 2000, 3000, 4000});
        const auto& listing = std::get<files::Listing>(answer->body);
        CHECK(listing.files.size() == 5000);
        CHECK(listing.truncated);
    }
}

TEST_CASE("An agent file backend handles failures and delayed listing completions", "[AgentFileBackend]")
{
    SECTION("an agent without file calls answers once with a failure")
    {
        Rig rig;
        rig.agent->refuse = true;
        rig.open();

        auto answer = rig.request(3, files::Request{files::List{files::FileType::Model, "", ""}});
        REQUIRE(answer.has_value());
        CHECK(answer->header.result == files::ERROR_PIPE);
        CHECK(std::get<files::Listing>(answer->body).files.empty());
    }

    SECTION("a synchronous callback followed by a nonzero return answers once")
    {
        Rig rig;
        rig.agent->list_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();

        files::Prepared prepared = rig.send(31, files::Request{files::List{files::FileType::Model, "", ""}});
        auto answer = rig.receive(prepared.unpack);
        REQUIRE(answer.has_value());
        CHECK(answer->header.result == files::SUCCESS);
        CHECK(std::get<files::Listing>(answer->body).files.size() == 2);
        CHECK_FALSE(rig.receive(prepared.unpack).has_value());
    }

    SECTION("a delayed listing completion after close is dropped")
    {
        Rig rig;
        rig.agent->list_defer = true;
        rig.open();

        files::Prepared prepared = rig.send(32, files::Request{files::List{files::FileType::Model, "", ""}});
        auto callback = rig.agent->take_list_callback();
        REQUIRE(static_cast<bool>(callback));
        CHECK_FALSE(rig.receive(prepared.unpack).has_value());

        rig.backend->close();
        callback(0, {entry("Cube.gcode", 10, 1)}, false);
        CHECK_FALSE(rig.receive(prepared.unpack).has_value());
    }
}

TEST_CASE("An agent file backend serves file pictures from their roots", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();
    rig.list_both();
    const std::string jpeg = std::string("\xFF\xD8picture", 9);
    const std::string png  = std::string("\x89PNGdata", 8);
    rig.agent->pictures["video_1.mp4"] = jpeg;
    rig.agent->pictures["Cube.gcode"]  = png;

    auto picture = rig.request(10, files::Request{files::Pictures{{{{"video_1.mp4", "video_1.mp4"}, "thumbnail"}}}});
    REQUIRE(picture.has_value());
    CHECK(picture->header.result == files::SUCCESS);
    const auto& video_preview = std::get<files::Preview>(picture->body);
    CHECK(video_preview.kind == files::Preview::Kind::Image);
    CHECK(video_preview.path == "video_1.mp4");
    CHECK(video_preview.mime == "image/jpeg");
    CHECK(copy_bytes(video_preview.bytes) == jpeg);
    CHECK(rig.agent->picture_roots == std::vector<PrinterFileRoot>{PrinterFileRoot::Timelapse});
    CHECK(rig.agent->picture_paths == std::vector<std::string>{"video_1.mp4"});

    auto png_reply = rig.request(11, files::Request{files::Pictures{{{{"Cube.gcode", "Cube.gcode"}, "thumbnail"}}}});
    REQUIRE(png_reply.has_value());
    CHECK(png_reply->header.result == files::SUCCESS);
    const auto& png_preview = std::get<files::Preview>(png_reply->body);
    CHECK(png_preview.kind == files::Preview::Kind::Image);
    CHECK(png_preview.path == "Cube.gcode");
    CHECK(png_preview.mime == "image/png");
    CHECK(copy_bytes(png_preview.bytes) == png);
    CHECK(rig.agent->picture_roots.back() == PrinterFileRoot::GCodes);

    auto missing = rig.request(12, files::Request{files::Pictures{{{{"Vase.gcode.3mf", "Vase.gcode.3mf"}, "thumbnail"}}}});
    REQUIRE(missing.has_value());
    CHECK(missing->header.result == files::SUCCESS);
    const auto& missing_preview = std::get<files::Preview>(missing->body);
    CHECK(missing_preview.kind == files::Preview::Kind::Missing);
    CHECK(missing_preview.path == "Vase.gcode.3mf");
    CHECK(missing_preview.bytes.empty());

    rig.agent->picture_results["Cube.gcode"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    rig.agent->pictures["Cube.gcode"]        = png;
    auto failed = rig.request(13, files::Request{files::Pictures{{{{"Cube.gcode", "Cube.gcode"}, "thumbnail"}}}});
    REQUIRE(failed.has_value());
    CHECK(std::get<files::Preview>(failed->body).kind == files::Preview::Kind::Missing);

    const std::size_t calls_before = rig.agent->picture_paths.size();
    auto legacy = rig.request(14, files::Request{files::Pictures{{{{"legacy.jpg", ""}, ""}}}});
    REQUIRE(legacy.has_value());
    CHECK(legacy->header.result == files::SUCCESS);
    const auto& legacy_preview = std::get<files::Preview>(legacy->body);
    CHECK(legacy_preview.kind == files::Preview::Kind::Missing);
    CHECK(legacy_preview.path.empty());
    CHECK(rig.agent->picture_paths.size() == calls_before);
}

TEST_CASE("An agent file backend sends multiple picture replies in order", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();
    rig.list_both();
    rig.agent->pictures["video_1.mp4"] = std::string("\xFF\xD8picture", 9);

    files::Pictures request;
    request.items.push_back({{"Vase.gcode.3mf", "Vase.gcode.3mf"}, "thumbnail"});
    request.items.push_back({{"video_1.mp4", "video_1.mp4"}, "thumbnail"});
    files::Prepared prepared = rig.send(15, files::Request{std::move(request)});

    auto first = rig.receive(prepared.unpack);
    REQUIRE(first.has_value());
    CHECK(first->header.result == files::CONTINUE);
    const auto& first_preview = std::get<files::Preview>(first->body);
    CHECK(first_preview.kind == files::Preview::Kind::Missing);
    CHECK(first_preview.path == "Vase.gcode.3mf");

    auto second = rig.receive(prepared.unpack);
    REQUIRE(second.has_value());
    CHECK(second->header.result == files::SUCCESS);
    const auto& second_preview = std::get<files::Preview>(second->body);
    CHECK(second_preview.kind == files::Preview::Kind::Image);
    CHECK(second_preview.path == "video_1.mp4");
    CHECK(second_preview.mime == "image/jpeg");
    CHECK_FALSE(rig.receive(prepared.unpack).has_value());
}

TEST_CASE("An agent file backend orders metadata replies and removes duplicate paths", "[AgentFileBackend]")
{
    Rig rig;
    PrinterFileMetadata b;
    b.estimated_time  = 20;
    b.filament_weight = 2.5;
    PrinterFileMetadata a;
    a.estimated_time  = 10;
    a.filament_weight = 1.5;
    rig.agent->metadata_by_path["B.gcode"] = b;
    rig.agent->metadata_by_path["A.gcode"] = a;
    rig.open();

    files::Prepared prepared = rig.send(12, files::Request{files::Metadata{{"B.gcode", "A.gcode", "B.gcode"}}});
    auto first = rig.receive(prepared.unpack);
    REQUIRE(first.has_value());
    CHECK(first->header.result == files::CONTINUE);
    const auto& first_preview = std::get<files::Preview>(first->body);
    CHECK(first_preview.kind == files::Preview::Kind::Metadata);
    CHECK(first_preview.path == "B.gcode");
    CHECK(first_preview.mime == "application/json");
    REQUIRE(first_preview.metadata.has_value());
    CHECK(first_preview.metadata->estimated_time == 20);
    CHECK_THAT(first_preview.metadata->filament_weight, WithinAbs(2.5, 1e-9));

    auto second = rig.receive(prepared.unpack);
    REQUIRE(second.has_value());
    CHECK(second->header.result == files::SUCCESS);
    const auto& second_preview = std::get<files::Preview>(second->body);
    CHECK(second_preview.kind == files::Preview::Kind::Metadata);
    CHECK(second_preview.path == "A.gcode");
    REQUIRE(second_preview.metadata.has_value());
    CHECK(second_preview.metadata->estimated_time == 10);
    CHECK_THAT(second_preview.metadata->filament_weight, WithinAbs(1.5, 1e-9));
    CHECK(rig.agent->metadata_paths == std::vector<std::string>{"B.gcode", "A.gcode"});
    CHECK(rig.agent->metadata_batch_calls.empty());
    CHECK_FALSE(rig.receive(prepared.unpack).has_value());
}

TEST_CASE("An agent file backend batches metadata and retries deferred entries", "[AgentFileBackend]")
{
    SECTION("duplicate batch results keep the first result")
    {
        Rig rig;
        rig.agent->batch = true;
        PrinterFileMetadata a;
        a.estimated_time  = 10;
        a.filament_weight = 1.5;
        PrinterFileMetadata b;
        b.estimated_time  = 20;
        b.filament_weight = 2.5;
        rig.agent->metadata_by_path["A.gcode"] = a;
        rig.agent->metadata_by_path["B.gcode"] = b;
        PrinterFileMetadataEntry duplicate;
        duplicate.path   = "A.gcode";
        duplicate.result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        duplicate.reason = "second result";
        rig.agent->metadata_batch_extra_results.push_back(duplicate);
        rig.open();

        files::Prepared prepared = rig.send(16, files::Request{files::Metadata{{"A.gcode", "B.gcode", "A.gcode"}}});
        auto first = rig.receive(prepared.unpack);
        REQUIRE(first.has_value());
        CHECK(first->header.result == files::CONTINUE);
        const auto& first_preview = std::get<files::Preview>(first->body);
        CHECK(first_preview.kind == files::Preview::Kind::Metadata);
        CHECK(first_preview.path == "A.gcode");
        REQUIRE(first_preview.metadata.has_value());
        CHECK(first_preview.metadata->estimated_time == 10);

        auto second = rig.receive(prepared.unpack);
        REQUIRE(second.has_value());
        CHECK(second->header.result == files::SUCCESS);
        const auto& second_preview = std::get<files::Preview>(second->body);
        CHECK(second_preview.kind == files::Preview::Kind::Metadata);
        CHECK(second_preview.path == "B.gcode");
        REQUIRE(second_preview.metadata.has_value());
        CHECK(second_preview.metadata->estimated_time == 20);

        REQUIRE(rig.agent->metadata_batch_calls.size() == 1);
        CHECK(rig.agent->metadata_batch_calls[0].root == PrinterFileRoot::GCodes);
        CHECK(rig.agent->metadata_batch_calls[0].dev_id == "printer-1");
        CHECK(rig.agent->metadata_batch_calls[0].paths == std::vector<std::string>{"A.gcode", "B.gcode"});
    }

    SECTION("a single path uses the single-file call even when batching is supported")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->meta.estimated_time = 7;
        rig.open();

        auto reply = rig.request(17, files::Request{files::Metadata{{"A.gcode"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        const auto& preview = std::get<files::Preview>(reply->body);
        CHECK(preview.kind == files::Preview::Kind::Metadata);
        CHECK(rig.agent->metadata_paths == std::vector<std::string>{"A.gcode"});
        CHECK(rig.agent->metadata_batch_calls.empty());
    }

    SECTION("deferred metadata retries stop at the attempt limit")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->metadata_batch_defer_all = true;
        rig.open();

        files::Prepared prepared = rig.send(18, files::Request{files::Metadata{{"A.gcode", "B.gcode"}}});
        auto first = rig.receive(prepared.unpack);
        REQUIRE(first.has_value());
        CHECK(first->header.result == files::CONTINUE);
        const auto& first_preview = std::get<files::Preview>(first->body);
        CHECK(first_preview.kind == files::Preview::Kind::Missing);
        CHECK(first_preview.path == "A.gcode");

        auto second = rig.receive(prepared.unpack);
        REQUIRE(second.has_value());
        CHECK(second->header.result == files::SUCCESS);
        const auto& second_preview = std::get<files::Preview>(second->body);
        CHECK(second_preview.kind == files::Preview::Kind::Missing);
        CHECK(second_preview.path == "B.gcode");
        REQUIRE(rig.agent->metadata_batch_calls.size() == 8);
        for (const auto& call : rig.agent->metadata_batch_calls)
            CHECK(call.paths == std::vector<std::string>{"A.gcode", "B.gcode"});
    }

    SECTION("a partial batch failure leaves the failed file missing")
    {
        Rig rig;
        rig.agent->batch = true;
        PrinterFileMetadata a;
        a.estimated_time = 10;
        rig.agent->metadata_by_path["A.gcode"] = a;
        rig.agent->metadata_result_by_path["B.gcode"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();

        files::Prepared prepared = rig.send(19, files::Request{files::Metadata{{"A.gcode", "B.gcode"}}});
        auto first = rig.receive(prepared.unpack);
        REQUIRE(first.has_value());
        CHECK(first->header.result == files::CONTINUE);
        const auto& first_preview = std::get<files::Preview>(first->body);
        CHECK(first_preview.kind == files::Preview::Kind::Metadata);
        CHECK(first_preview.path == "A.gcode");

        auto second = rig.receive(prepared.unpack);
        REQUIRE(second.has_value());
        CHECK(second->header.result == files::SUCCESS);
        const auto& second_preview = std::get<files::Preview>(second->body);
        CHECK(second_preview.kind == files::Preview::Kind::Missing);
        CHECK(second_preview.path == "B.gcode");
        CHECK(rig.agent->metadata_batch_calls.size() == 1);
    }

    SECTION("a batch dispatch failure answers missing for every file")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->metadata_batch_invoke = false;
        rig.agent->metadata_batch_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();

        files::Prepared prepared = rig.send(20, files::Request{files::Metadata{{"A.gcode", "B.gcode"}}});
        auto first = rig.receive(prepared.unpack);
        REQUIRE(first.has_value());
        CHECK(first->header.result == files::CONTINUE);
        CHECK(std::get<files::Preview>(first->body).kind == files::Preview::Kind::Missing);
        auto second = rig.receive(prepared.unpack);
        REQUIRE(second.has_value());
        CHECK(second->header.result == files::SUCCESS);
        CHECK(std::get<files::Preview>(second->body).kind == files::Preview::Kind::Missing);
        CHECK(rig.agent->metadata_batch_calls.size() == 1);
    }
}

TEST_CASE("An agent file backend downloads files in ranged chunks with a whole-file checksum", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();
    rig.list_both();
    rig.agent->contents["video_1.mp4"] = "abcdefghij";

    files::Prepared prepared = rig.send(20, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
    std::vector<std::int64_t> offsets;
    std::vector<std::int64_t> totals;
    std::vector<std::string>  parts;
    std::vector<bool>         checksum_errors;
    std::string               checksum;
    for (int i = 0; i < 3; ++i) {
        auto reply = rig.receive(prepared.unpack);
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == (i < 2 ? files::CONTINUE : files::SUCCESS));
        const auto& chunk = std::get<files::DownloadChunk>(reply->body);
        offsets.push_back(chunk.offset);
        totals.push_back(chunk.total);
        parts.push_back(copy_bytes(chunk.bytes));
        checksum_errors.push_back(chunk.checksum_error);
        if (i == 2) {
            REQUIRE(chunk.checksum.has_value());
            checksum = *chunk.checksum;
        } else {
            CHECK_FALSE(chunk.checksum.has_value());
        }
    }
    CHECK_FALSE(rig.receive(prepared.unpack).has_value());
    CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{10});
    CHECK(rig.agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                   {PrinterFileRoot::Timelapse, "video_1.mp4"}});
    CHECK(offsets == std::vector<std::int64_t>{0, 4, 8});
    CHECK(totals == std::vector<std::int64_t>{10, 10, 10});
    REQUIRE(parts.size() == 3);
    CHECK(parts[0].size() == 4);
    CHECK(parts[1].size() == 4);
    CHECK(parts[2].size() == 2);
    CHECK(parts[0] + parts[1] + parts[2] == "abcdefghij");
    CHECK_FALSE(checksum_errors[0]);
    CHECK_FALSE(checksum_errors[1]);
    CHECK_FALSE(checksum_errors[2]);
    CHECK(checksum == "a925576942e94b2ef57a066101b48876");
}

TEST_CASE("An agent file backend handles empty, binary, and growing downloads", "[AgentFileBackend]")
{
    SECTION("an empty file answers once with zero length")
    {
        Rig rig;
        rig.agent->timelapse = {entry("empty.mp4", 0, 10)};
        rig.open();
        rig.list_both();

        auto reply = rig.request(21, files::Request{files::Download{{"empty.mp4", "empty.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        const auto& chunk = std::get<files::DownloadChunk>(reply->body);
        CHECK(chunk.offset == 0);
        CHECK(chunk.total == 0);
        CHECK(chunk.bytes.empty());
        CHECK_FALSE(chunk.checksum_error);
        REQUIRE(chunk.checksum.has_value());
        CHECK(*chunk.checksum == "d41d8cd98f00b204e9800998ecf8427e");
        CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{0});
    }

    SECTION("binary file contents survive unchanged")
    {
        Rig rig;
        const std::string binary("\x00\x01\xFF\xFE\x7F\x80", 6);
        rig.agent->timelapse = {entry("bin.mp4", 6, 10)};
        rig.agent->contents["bin.mp4"] = binary;
        rig.agent->range = 2;
        rig.open();
        rig.list_both();

        files::Prepared prepared = rig.send(22, files::Request{files::Download{{"bin.mp4", "bin.mp4"}}});
        std::string file;
        int chunks = 0;
        for (;;) {
            auto reply = rig.receive(prepared.unpack);
            if (!reply.has_value())
                break;
            const auto& chunk = std::get<files::DownloadChunk>(reply->body);
            file += copy_bytes(chunk.bytes);
            ++chunks;
            CHECK_FALSE(chunk.checksum_error);
            if (reply->header.result == files::SUCCESS)
                CHECK(chunk.checksum.has_value());
            else
                CHECK(reply->header.result == files::CONTINUE);
        }
        CHECK(chunks == 3);
        CHECK(file == binary);
    }

    SECTION("a held chunk reaching the listed total marks the intermediate checksum error")
    {
        Rig rig;
        rig.agent->timelapse = {entry("grow.mp4", 2, 10)};
        rig.agent->contents["grow.mp4"] = "abcd";
        rig.agent->range = 2;
        rig.open();
        rig.list_both();

        files::Prepared prepared = rig.send(23, files::Request{files::Download{{"grow.mp4", "grow.mp4"}}});
        auto first = rig.receive(prepared.unpack);
        REQUIRE(first.has_value());
        CHECK(first->header.result == files::CONTINUE);
        const auto& first_chunk = std::get<files::DownloadChunk>(first->body);
        CHECK(first_chunk.offset == 0);
        CHECK(first_chunk.total == 2);
        CHECK(copy_bytes(first_chunk.bytes) == "ab");
        CHECK(first_chunk.checksum_error);
        CHECK_FALSE(first_chunk.checksum.has_value());

        auto second = rig.receive(prepared.unpack);
        REQUIRE(second.has_value());
        CHECK(second->header.result == files::SUCCESS);
        const auto& second_chunk = std::get<files::DownloadChunk>(second->body);
        CHECK(second_chunk.offset == 2);
        CHECK(second_chunk.total == 4);
        CHECK(copy_bytes(second_chunk.bytes) == "cd");
        CHECK_FALSE(second_chunk.checksum_error);
        CHECK(second_chunk.checksum.has_value());
        CHECK_FALSE(rig.receive(prepared.unpack).has_value());
    }
}

TEST_CASE("An agent file backend reports download failures and update requirements", "[AgentFileBackend]")
{
    SECTION("an update requirement callback maps to PRINTER_UPDATE_REQUIRED")
    {
        Rig rig;
        rig.agent->read_done_results["video_1.mp4"] = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        rig.open();
        rig.list_both();

        auto reply = rig.request(24, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::PRINTER_UPDATE_REQUIRED);
        const auto& chunk = std::get<files::DownloadChunk>(reply->body);
        CHECK(chunk.offset == 0);
        CHECK(chunk.total == 0);
        CHECK(chunk.bytes.empty());
        CHECK_FALSE(chunk.checksum_error);
    }

    SECTION("a callback failure maps to ERROR_PIPE")
    {
        Rig rig;
        rig.agent->read_done_results["video_1.mp4"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();
        rig.list_both();

        auto reply = rig.request(25, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        CHECK(std::get<files::DownloadChunk>(reply->body).bytes.empty());
    }

    SECTION("a return-only read failure maps to ERROR_PIPE")
    {
        Rig rig;
        rig.agent->read_invoke = false;
        rig.agent->read_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();
        rig.list_both();

        files::Prepared prepared = rig.send(26, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        auto reply = rig.receive(prepared.unpack);
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        CHECK_FALSE(rig.receive(prepared.unpack).has_value());
    }

    SECTION("a synchronous callback followed by a nonzero return answers once")
    {
        Rig rig;
        rig.agent->read_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.agent->contents["video_1.mp4"] = "ab";
        rig.open();
        rig.list_both();

        auto reply = rig.request(27, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        CHECK(copy_bytes(std::get<files::DownloadChunk>(reply->body).bytes) == "ab");
    }
}

TEST_CASE("An agent file backend deletes files from the root they were listed in", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();
    rig.list_both();

    auto gcode = rig.request(40, files::Request{files::Remove{true, {"Cube.gcode"}}});
    REQUIRE(gcode.has_value());
    CHECK(gcode->header.result == files::SUCCESS);
    CHECK(rig.agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                    {PrinterFileRoot::GCodes, "Cube.gcode"}});

    auto video = rig.request(41, files::Request{files::Remove{true, {"video_1.mp4"}}});
    REQUIRE(video.has_value());
    CHECK(video->header.result == files::SUCCESS);
    CHECK(rig.agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                    {PrinterFileRoot::GCodes, "Cube.gcode"},
                                    {PrinterFileRoot::Timelapse, "video_1.mp4"}});

    auto names_only = rig.request(42, files::Request{files::Remove{false, {"Cube.gcode"}}});
    REQUIRE(names_only.has_value());
    CHECK(names_only->header.result == files::SUCCESS);
    CHECK(rig.agent->deleted.size() == 2);
}

TEST_CASE("An agent file backend deletes several files sequentially with the first failure", "[AgentFileBackend]")
{
    SECTION("mixed roots are deleted in request order")
    {
        Rig rig;
        rig.open();
        rig.list_both();

        auto reply = rig.request(43, files::Request{files::Remove{true, {"Cube.gcode", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        CHECK(rig.agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                        {PrinterFileRoot::GCodes, "Cube.gcode"},
                                        {PrinterFileRoot::Timelapse, "video_1.mp4"}});
        CHECK(rig.agent->delete_batches.empty());
    }

    SECTION("the first failure is reported after continuing")
    {
        Rig rig;
        rig.agent->delete_results["video_1.mp4"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();
        rig.list_both();

        auto reply = rig.request(44, files::Request{files::Remove{true, {"Cube.gcode", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        REQUIRE(rig.agent->deleted.size() == 2);
        CHECK(rig.agent->deleted[0].second == "Cube.gcode");
        CHECK(rig.agent->deleted[1].second == "video_1.mp4");
    }

    SECTION("a return-only delete failure answers a failure")
    {
        Rig rig;
        rig.agent->delete_invoke = false;
        rig.agent->delete_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();
        rig.list_both();

        auto reply = rig.request(45, files::Request{files::Remove{true, {"Cube.gcode"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        CHECK(rig.agent->deleted.size() == 1);
    }
}

TEST_CASE("An agent file backend batches deletes by root and keeps failures", "[AgentFileBackend]")
{
    SECTION("mixed roots are grouped and sent once per root")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.open();
        rig.list_both();

        auto reply = rig.request(46, files::Request{files::Remove{true, {"Cube.gcode", "video_1.mp4", "Vase.gcode.3mf"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        REQUIRE(rig.agent->delete_batches.size() == 2);
        CHECK(rig.agent->delete_batches[0].root == PrinterFileRoot::GCodes);
        CHECK(rig.agent->delete_batches[0].paths == std::vector<std::string>{"Cube.gcode", "Vase.gcode.3mf"});
        CHECK(rig.agent->delete_batches[1].root == PrinterFileRoot::Timelapse);
        CHECK(rig.agent->delete_batches[1].paths == std::vector<std::string>{"video_1.mp4"});
    }

    SECTION("a partial failure continues to the next root group")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->delete_batch_failed = {"Cube.gcode"};
        rig.open();
        rig.list_both();

        auto reply = rig.request(47, files::Request{files::Remove{true, {"Cube.gcode", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        REQUIRE(rig.agent->delete_batches.size() == 2);
        CHECK(rig.agent->delete_batches[0].root == PrinterFileRoot::GCodes);
        CHECK(rig.agent->delete_batches[1].root == PrinterFileRoot::Timelapse);
    }

    SECTION("a dispatch failure reports a failure")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->delete_batch_dispatch_fail = true;
        rig.open();
        rig.list_both();

        auto reply = rig.request(48, files::Request{files::Remove{true, {"Cube.gcode", "video_1.mp4"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::ERROR_PIPE);
        CHECK(rig.agent->delete_batches.size() == 2);
    }

    SECTION("a synchronous callback followed by a nonzero return answers once")
    {
        Rig rig;
        rig.agent->batch = true;
        rig.agent->delete_batch_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();
        rig.list_both();

        auto reply = rig.request(49, files::Request{files::Remove{true, {"Cube.gcode", "Vase.gcode.3mf"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        CHECK(rig.agent->delete_batches.size() == 1);
    }
}

TEST_CASE("An agent file backend cancels tasks before dispatch and during reads", "[AgentFileBackend]")
{
    SECTION("cancellation before dispatch answers nothing for the cancelled request")
    {
        Rig rig;
        rig.open();
        rig.list_both();
        rig.agent->contents["video_1.mp4"] = "abcdefghij";

        auto cancel = rig.request(30, files::Request{files::Cancel{{21}}});
        REQUIRE(cancel.has_value());
        CHECK(cancel->header.result == files::SUCCESS);
        const auto& cancelled = std::get<files::Cancelled>(cancel->body);
        CHECK(cancelled.tasks == std::vector<std::uint32_t>{21});

        files::Prepared cancelled_download = rig.send(21, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        CHECK_FALSE(rig.receive(cancelled_download.unpack).has_value());

        auto cancel_list = rig.request(31, files::Request{files::Cancel{{32}}});
        REQUIRE(cancel_list.has_value());
        files::Prepared cancelled_list = rig.send(32, files::Request{files::List{files::FileType::Model, "", ""}});
        CHECK_FALSE(rig.receive(cancelled_list.unpack).has_value());

        auto live_list = rig.request(22, files::Request{files::List{files::FileType::Model, "", ""}});
        // A new request id is not cancelled; this proves cancellation is per task id.
        REQUIRE(live_list.has_value());
    }

    SECTION("cancellation during a deferred read stops the transfer")
    {
        Rig rig;
        rig.open();
        rig.list_both();
        rig.agent->read_defer = true;

        files::Prepared download = rig.send(10, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        auto chunk = rig.agent->take_chunk_callback();
        auto done  = rig.agent->take_done_callback();
        REQUIRE(static_cast<bool>(chunk));
        REQUIRE(static_cast<bool>(done));
        CHECK_FALSE(rig.receive(download.unpack).has_value());

        auto cancel = rig.request(11, files::Request{files::Cancel{{10}}});
        REQUIRE(cancel.has_value());
        CHECK(cancel->header.result == files::SUCCESS);

        CHECK_FALSE(chunk(0, "abcd"));
        done(0);
        CHECK_FALSE(rig.receive(download.unpack).has_value());
    }

    SECTION("cancellation after a chunk was queued stops later chunks")
    {
        Rig rig;
        rig.open();
        rig.list_both();
        rig.agent->read_defer = true;
        rig.agent->contents["video_1.mp4"] = "abcdefghij";

        files::Prepared download = rig.send(20, files::Request{files::Download{{"video_1.mp4", "video_1.mp4"}}});
        auto chunk = rig.agent->take_chunk_callback();
        auto done  = rig.agent->take_done_callback();
        REQUIRE(static_cast<bool>(chunk));
        REQUIRE(static_cast<bool>(done));
        CHECK(chunk(0, "ab"));
        CHECK(chunk(2, "cd"));

        auto cancel = rig.send(21, files::Request{files::Cancel{{20}}});

        auto queued = rig.receive(download.unpack);
        REQUIRE(queued.has_value());
        CHECK(queued->header.result == files::CONTINUE);
        const auto& queued_chunk = std::get<files::DownloadChunk>(queued->body);
        CHECK(queued_chunk.offset == 0);
        CHECK(copy_bytes(queued_chunk.bytes) == "ab");

        auto cancel_reply = rig.receive(cancel.unpack);
        REQUIRE(cancel_reply.has_value());
        CHECK(cancel_reply->header.result == files::SUCCESS);
        const auto& cancelled = std::get<files::Cancelled>(cancel_reply->body);
        CHECK(cancelled.tasks == std::vector<std::uint32_t>{20});

        CHECK_FALSE(chunk(4, "ef"));
        done(0);
        CHECK_FALSE(rig.receive(download.unpack).has_value());
    }
}

TEST_CASE("An agent file backend resolves the agent again on each open", "[AgentFileBackend]")
{
    Rig rig;
    CHECK(rig.resolver->calls == 0);
    rig.open();
    CHECK(rig.resolver->calls == 1);
    auto first = rig.request(1, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(first.has_value());
    CHECK(rig.agent->listed.size() == 1);
    CHECK(rig.agent->last_dev_id == "printer-1");

    auto second_agent = std::make_shared<FakeFileOperations>();
    second_agent->gcodes = {entry("Second.gcode", 5, 2)};
    rig.resolver->agent = second_agent;
    REQUIRE(rig.backend->open("printer-2") == 0);
    CHECK(rig.resolver->calls == 2);

    auto second = rig.request(2, files::Request{files::List{files::FileType::Model, "", ""}});
    REQUIRE(second.has_value());
    const auto& listing = std::get<files::Listing>(second->body);
    REQUIRE(listing.files.size() == 1);
    CHECK(listing.files[0].name == "Second.gcode");
    CHECK(second_agent->listed.size() == 1);
    CHECK(second_agent->last_dev_id == "printer-2");
    CHECK(rig.agent->listed.size() == 1);

    rig.resolver->agent = nullptr;
    REQUIRE(rig.backend->open("printer-3") == -1);
    CHECK(rig.resolver->calls == 3);
    files::Prepared prepared = rig.send(3, files::Request{files::List{files::FileType::Model, "", ""}});
    CHECK_FALSE(rig.receive(prepared.unpack).has_value());
}

TEST_CASE("An agent file backend remembers each file's root and listed size", "[AgentFileBackend]")
{
    Rig rig;
    rig.agent->gcodes    = {entry("Model.gcode", 3, 10)};
    rig.agent->timelapse = {entry("Clip.mp4", 5, 20)};
    rig.agent->contents["Model.gcode"] = "abc";
    rig.agent->contents["Clip.mp4"]    = "12345";
    rig.agent->range = 5;
    rig.open();
    rig.list_both();

    auto model = rig.request(4, files::Request{files::Download{{"Model.gcode", "Model.gcode"}}});
    REQUIRE(model.has_value());
    CHECK(model->header.result == files::SUCCESS);
    CHECK(copy_bytes(std::get<files::DownloadChunk>(model->body).bytes) == "abc");

    auto clip = rig.request(5, files::Request{files::Download{{"Clip.mp4", "Clip.mp4"}}});
    REQUIRE(clip.has_value());
    CHECK(clip->header.result == files::SUCCESS);
    CHECK(copy_bytes(std::get<files::DownloadChunk>(clip->body).bytes) == "12345");

    CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{3, 5});
    CHECK(rig.agent->reads == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                   {PrinterFileRoot::GCodes, "Model.gcode"},
                                   {PrinterFileRoot::Timelapse, "Clip.mp4"}});
}

TEST_CASE("An agent file backend refuses upload and media ability requests", "[AgentFileBackend]")
{
    Rig rig;
    rig.open();

    auto upload = rig.request(50, files::Request{files::BeginUpload{"internal", "file.gcode", 123}});
    REQUIRE(upload.has_value());
    CHECK(upload->header.result == files::API_VERSION_UNSUPPORT);
    const auto& ready = std::get<files::UploadReady>(upload->body);
    CHECK(ready.chunk_kib == 0);
    CHECK(ready.offset == 0);

    auto chunk = rig.request(51, files::Request{files::UploadChunk{0, 0, "abc", std::nullopt}});
    REQUIRE(chunk.has_value());
    CHECK(chunk->header.result == files::API_VERSION_UNSUPPORT);
    CHECK(std::get<files::UploadReady>(chunk->body).offset == 0);

    auto ability = rig.request(52, files::Request{files::MediaAbility{2}});
    REQUIRE(ability.has_value());
    CHECK(ability->header.result == files::API_VERSION_UNSUPPORT);
    CHECK(std::get<files::StorageList>(ability->body).storage.empty());
}

TEST_CASE("An agent file backend fetches model metadata for model requests", "[AgentFileBackend]")
{
    SECTION("metadata is returned as model metadata")
    {
        Rig rig;
        PrinterFileMetadata meta;
        meta.estimated_time  = 3725;
        meta.filament_weight = 31.6;
        rig.agent->metadata_by_path["Cube.gcode"] = meta;
        rig.open();

        auto reply = rig.request(60, files::Request{files::FetchModel{"Cube.gcode", {"thumb.png"}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        const auto& model = std::get<files::ModelData>(reply->body);
        CHECK(model.bytes.empty());
        REQUIRE(model.metadata.has_value());
        CHECK(model.metadata->estimated_time == 3725);
        CHECK_THAT(model.metadata->filament_weight, WithinAbs(31.6, 1e-9));
        CHECK(rig.agent->metadata_paths == std::vector<std::string>{"Cube.gcode"});
        CHECK(rig.agent->metadata_batch_calls.empty());
    }

    SECTION("metadata failure still answers with an empty model")
    {
        Rig rig;
        rig.agent->metadata_result_by_path["Cube.gcode"] = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();

        auto reply = rig.request(61, files::Request{files::FetchModel{"Cube.gcode", {}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        const auto& model = std::get<files::ModelData>(reply->body);
        CHECK(model.bytes.empty());
        CHECK_FALSE(model.metadata.has_value());
    }

    SECTION("a return-only metadata failure still answers with an empty model")
    {
        Rig rig;
        rig.agent->metadata_invoke = false;
        rig.agent->metadata_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        rig.open();

        auto reply = rig.request(62, files::Request{files::FetchModel{"Cube.gcode", {}}});
        REQUIRE(reply.has_value());
        CHECK(reply->header.result == files::SUCCESS);
        const auto& model = std::get<files::ModelData>(reply->body);
        CHECK(model.bytes.empty());
        CHECK_FALSE(model.metadata.has_value());
    }
}

TEST_CASE("An OPCP printer is offered to print only G-code, plain or sliced in a .gcode.3mf", "[AgentFileBackend]")
{
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Cube.gcode"));
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Vase.GCODE.3MF"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("Project.3mf"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("notes.txt"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("gcode"));
}

TEST_CASE("A folder of the model view lies inside the one above it, and folders come before files", "[AgentFileBackend]")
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
