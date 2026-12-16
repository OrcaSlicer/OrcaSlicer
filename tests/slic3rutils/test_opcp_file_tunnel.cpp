#include <catch2/catch_test_macros.hpp>

// PrinterFileSystem uses the dynamic form of the tunnel API.
#define BAMBU_DYNAMIC
#include <slic3r/GUI/Printer/BambuTunnel.h>
#include <memory>
#include <slic3r/GUI/Printer/OpcpFileTunnel.hpp>
#include <slic3r/GUI/Printer/PrinterFileSystem.h>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/OrcaPrinterAgent.hpp>
#include <slic3r/Utils/bambu_networking.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::GUI;
using nlohmann::json;

namespace {

// PrinterFileSystem's command numbers and the results the tunnel answers with.
constexpr int LIST_INFO     = 0x0001;
constexpr int SUB_FILE      = 0x0002;
constexpr int FILE_DEL      = 0x0003;
constexpr int FILE_DOWNLOAD = 0x0004;
constexpr int TASK_CANCEL   = 0x1000;
constexpr int SUCCESS       = 0;
constexpr int CONTINUE      = 1;
constexpr int ERROR_PIPE    = 3;
constexpr int UNSUPPORTED   = 18;

// A printer's files, answered at once.
class FilesAgent final : public OrcaPrinterAgent
{
public:
    FilesAgent() : OrcaPrinterAgent("") {}

    std::vector<PrinterFileEntry>      gcodes;
    std::vector<PrinterFileEntry>      timelapse;
    std::map<std::string, std::string> pictures;
    std::map<std::string, std::string> contents;
    PrinterFileMetadata                meta;
    std::uint64_t                      range = 4;
    // An agent without file calls only returns an error.
    bool                               refuse = false;
    // Whether the printer left entries out of its lists.
    bool                               truncated = false;
    // The entries of each page of a list, which then says whether entries follow; 0 sends a list whole.
    std::size_t                        page = 0;
    // A printer that ignores the offset sends the first page whatever it asks.
    bool                               ignore_offset = false;
    // The offset from which a page fails.
    std::size_t                        fail_from = SIZE_MAX;
    std::vector<std::size_t>           offsets;

    // The G-code files of each folder but the root, by its path.
    std::map<std::string, std::vector<PrinterFileEntry>> folders;

    std::vector<PrinterFileRoot> picture_roots;
    std::vector<std::uint64_t>   read_sizes;
    std::vector<std::pair<PrinterFileRoot, std::string>> deleted;
    std::vector<std::pair<PrinterFileRoot, std::string>> listed;

    int list_printer_files(const std::string&, PrinterFileRoot root, const std::string& path, std::size_t offset, PrinterFileListFn callback) override
    {
        if (refuse)
            return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        listed.emplace_back(root, path);
        offsets.push_back(offset);
        const std::vector<PrinterFileEntry>& all = root == PrinterFileRoot::Timelapse ? timelapse : path.empty() ? gcodes : folders[path];
        if (offset >= fail_from)
            callback(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {}, false);
        else if (page == 0)
            callback(BAMBU_NETWORK_SUCCESS, all, truncated);
        else {
            const std::size_t from = ignore_offset ? 0 : std::min(offset, all.size());
            const std::size_t to   = std::min(from + page, all.size());
            callback(BAMBU_NETWORK_SUCCESS, std::vector<PrinterFileEntry>(all.begin() + from, all.begin() + to), to < all.size());
        }
        return BAMBU_NETWORK_SUCCESS;
    }
    int get_printer_file_thumbnail(const std::string&, PrinterFileRoot root, const std::string& path, PrinterFileThumbnailFn callback) override
    {
        picture_roots.push_back(root);
        callback(BAMBU_NETWORK_SUCCESS, pictures[path]);
        return BAMBU_NETWORK_SUCCESS;
    }
    int get_printer_file_metadata(const std::string&, const std::string&, PrinterFileMetadataFn callback) override
    {
        callback(BAMBU_NETWORK_SUCCESS, meta);
        return BAMBU_NETWORK_SUCCESS;
    }
    int delete_printer_file(const std::string&, PrinterFileRoot root, const std::string& path, PrinterFileDeleteFn callback) override
    {
        deleted.emplace_back(root, path);
        callback(BAMBU_NETWORK_SUCCESS);
        return BAMBU_NETWORK_SUCCESS;
    }
    int read_printer_file(const std::string&, PrinterFileRoot, const std::string& path, std::uint64_t size, PrinterFileChunkFn chunk,
                          PrinterFileReadFn done) override
    {
        read_sizes.push_back(size);
        const std::string& bytes = contents[path];
        for (std::uint64_t offset = 0; offset < bytes.size(); offset += range)
            if (!chunk(offset, bytes.substr(offset, range))) {
                done(BAMBU_NETWORK_ERR_CANCELED);
                return BAMBU_NETWORK_SUCCESS;
            }
        done(BAMBU_NETWORK_SUCCESS);
        return BAMBU_NETWORK_SUCCESS;
    }
};

struct Reply
{
    json        header;
    std::string payload;
};

std::string request(int cmdtype, std::uint32_t sequence, json req)
{
    return json{{"cmdtype", cmdtype}, {"sequence", sequence}, {"req", std::move(req)}}.dump();
}

// Every reply waiting in the tunnel, split as PrinterFileSystem splits it.
std::vector<Reply> replies(OpcpFileTunnel& tunnel)
{
    std::vector<Reply> all;
    Bambu_Sample       sample{};
    while (tunnel.read_sample(sample) == Bambu_success) {
        const std::string text(reinterpret_cast<const char*>(sample.buffer), std::size_t(sample.size));
        const auto        blank = text.find("\n\n");
        all.push_back({json::parse(text.substr(0, blank)), blank == std::string::npos ? std::string() : text.substr(blank + 2)});
    }
    return all;
}

PrinterFileEntry entry(std::string path, std::uint64_t size, std::int64_t modified)
{
    PrinterFileEntry file;
    file.path     = path;
    file.name     = path.substr(path.rfind('/') + 1);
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

struct Rig
{
    std::shared_ptr<FilesAgent> agent = std::make_shared<FilesAgent>();
    OpcpFileTunnel              tunnel{"printer-1", agent};

    Rig()
    {
        agent->gcodes    = {entry("Cube.gcode", 1000, 1700000000), entry("Vase.gcode.3mf", 2000, 1700000100), entry("notes.txt", 10, 1)};
        agent->timelapse = {entry("video_1.mp4", 10, 1700000200)};
    }

    std::vector<Reply> send(int cmdtype, std::uint32_t sequence, json req)
    {
        tunnel.send_message(request(cmdtype, sequence, std::move(req)));
        return replies(tunnel);
    }
    void list_both()
    {
        send(LIST_INFO, 1, {{"type", "model"}});
        send(LIST_INFO, 2, {{"type", "timelapse"}});
    }
};

std::vector<std::string> names(const Reply& reply)
{
    std::vector<std::string> list;
    for (const auto& file : reply.header["reply"]["file_lists"])
        list.push_back(file["name"].get<std::string>());
    return list;
}

} // namespace

TEST_CASE("An OPCP printer's files are its G-code and projects, and its timelapse videos", "[OpcpFileTunnel]")
{
    Rig rig;

    const auto models = rig.send(LIST_INFO, 7, {{"type", "model"}, {"storage", "internal"}, {"api_version", 2}});
    REQUIRE(models.size() == 1);
    CHECK(models[0].header["result"] == SUCCESS);
    CHECK(models[0].header["sequence"] == 7);
    CHECK(names(models[0]) == std::vector<std::string>{"Cube.gcode", "Vase.gcode.3mf"});
    const json& cube = models[0].header["reply"]["file_lists"][0];
    CHECK(cube["path"] == "Cube.gcode");
    CHECK(cube["size"] == 1000);
    CHECK(cube["time"] == 1700000000);

    const auto videos = rig.send(LIST_INFO, 8, {{"type", "timelapse"}});
    REQUIRE(videos.size() == 1);
    CHECK(names(videos[0]) == std::vector<std::string>{"video_1.mp4"});

    // Bambu's video listing has no OPCP root.
    const auto other = rig.send(LIST_INFO, 9, {{"type", "video"}});
    REQUIRE(other.size() == 1);
    CHECK(other[0].header["reply"]["file_lists"].empty());
}

TEST_CASE("The model listing shows one folder at a time, its folders marked; the videos have none", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.agent->gcodes.insert(rig.agent->gcodes.begin(), folder("archive"));
    rig.agent->folders["archive"] = {folder("archive/2026"), entry("archive/Old.gcode", 30, 1690000100)};
    rig.agent->timelapse.push_back(folder("thumbs"));

    const auto top = rig.send(LIST_INFO, 60, {{"type", "model"}});
    REQUIRE(top.size() == 1);
    CHECK(names(top[0]) == std::vector<std::string>{"archive", "Cube.gcode", "Vase.gcode.3mf"});
    CHECK(top[0].header["reply"]["file_lists"][0]["is_dir"] == true);
    CHECK(top[0].header["reply"]["file_lists"][1]["is_dir"] == false);

    const auto inside = rig.send(LIST_INFO, 61, {{"type", "model"}, {"path", "archive"}});
    REQUIRE(inside.size() == 1);
    CHECK(names(inside[0]) == std::vector<std::string>{"2026", "Old.gcode"});
    CHECK(inside[0].header["reply"]["file_lists"][0]["path"] == "archive/2026");
    CHECK(inside[0].header["reply"]["file_lists"][1]["path"] == "archive/Old.gcode");

    // The videos are all at the top of their root, whatever path the request names.
    const auto videos = rig.send(LIST_INFO, 62, {{"type", "timelapse"}, {"path", "archive"}});
    REQUIRE(videos.size() == 1);
    CHECK(names(videos[0]) == std::vector<std::string>{"video_1.mp4"});
    CHECK(rig.agent->listed == std::vector<std::pair<PrinterFileRoot, std::string>>{
                                   {PrinterFileRoot::GCodes, ""}, {PrinterFileRoot::GCodes, "archive"}, {PrinterFileRoot::Timelapse, ""}});

    // A file of the folder listed downloads from its root, with its size.
    rig.agent->contents["archive/Old.gcode"] = "abc";
    const auto file = rig.send(FILE_DOWNLOAD, 63, {{"path", "archive/Old.gcode"}});
    CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{30});
    REQUIRE_FALSE(file.empty());
    CHECK(file.back().header["result"] == SUCCESS);
}

TEST_CASE("A list the printer cut short says so", "[OpcpFileTunnel]")
{
    Rig rig;
    CHECK_FALSE(rig.send(LIST_INFO, 4, {{"type", "model"}})[0].header["reply"]["truncated"].get<bool>());
    rig.agent->truncated = true;
    const auto answer = rig.send(LIST_INFO, 5, {{"type", "model"}});
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].header["reply"]["truncated"].get<bool>());
}

TEST_CASE("A directory the printer sends a page at a time is read whole", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.agent->gcodes = {entry("E.gcode", 1, 5), entry("D.gcode", 1, 4), entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
    rig.agent->page   = 2;
    const auto answer = rig.send(LIST_INFO, 20, {{"type", "model"}});
    REQUIRE(answer.size() == 1);
    CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 2, 4});
    CHECK(names(answer[0]) == std::vector<std::string>{"E.gcode", "D.gcode", "C.gcode", "B.gcode", "A.gcode"});
    CHECK_FALSE(answer[0].header["reply"]["truncated"].get<bool>());
}

TEST_CASE("A listing that cannot read the rest of a directory says it is cut short", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.agent->gcodes = {entry("C.gcode", 1, 3), entry("B.gcode", 1, 2), entry("A.gcode", 1, 1)};
    rig.agent->page   = 2;

    SECTION("a printer that ignores the offset") {
        rig.agent->ignore_offset = true;
        const auto answer        = rig.send(LIST_INFO, 21, {{"type", "model"}});
        REQUIRE(answer.size() == 1);
        CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 2});
        CHECK(names(answer[0]) == std::vector<std::string>{"C.gcode", "B.gcode"});
        CHECK(answer[0].header["reply"]["truncated"].get<bool>());
    }
    SECTION("a later page that fails") {
        rig.agent->fail_from = 2;
        const auto answer    = rig.send(LIST_INFO, 22, {{"type", "model"}});
        REQUIRE(answer.size() == 1);
        CHECK(answer[0].header["result"] == SUCCESS);
        CHECK(names(answer[0]) == std::vector<std::string>{"C.gcode", "B.gcode"});
        CHECK(answer[0].header["reply"]["truncated"].get<bool>());
    }
    SECTION("a directory past the most a listing reads") {
        rig.agent->gcodes.clear();
        for (int i = 0; i < 6000; ++i)
            rig.agent->gcodes.push_back(entry("file_" + std::to_string(i) + ".gcode", 1, 6000 - i));
        rig.agent->page   = 1000;
        const auto answer = rig.send(LIST_INFO, 23, {{"type", "model"}});
        REQUIRE(answer.size() == 1);
        CHECK(rig.agent->offsets == std::vector<std::size_t>{0, 1000, 2000, 3000, 4000});
        CHECK(answer[0].header["reply"]["file_lists"].size() == 5000);
        CHECK(answer[0].header["reply"]["truncated"].get<bool>());
    }
}

TEST_CASE("An OPCP printer is offered to print only G-code, plain or sliced in a .gcode.3mf", "[OpcpFileTunnel]")
{
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Cube.gcode"));
    CHECK(PrinterFileSystem::IsOpcpPrintableName("Vase.GCODE.3MF"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("Project.3mf"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("notes.txt"));
    CHECK_FALSE(PrinterFileSystem::IsOpcpPrintableName("gcode"));
}

TEST_CASE("A failed listing, or an agent without file calls, answers once with a failure", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.agent->refuse = true;
    const auto answer = rig.send(LIST_INFO, 3, {{"type", "model"}});
    REQUIRE(answer.size() == 1);
    CHECK(answer[0].header["result"] == ERROR_PIPE);
}

TEST_CASE("A file's picture comes from its own root, and a metadata request is answered with each file's metadata", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.list_both();
    rig.agent->pictures["video_1.mp4"] = std::string("\xFF\xD8picture", 9);
    rig.agent->meta.estimated_time     = 3725;
    rig.agent->meta.filament_weight    = 31.6;

    const auto picture = rig.send(SUB_FILE, 10, {{"paths", {"video_1.mp4#thumbnail"}}});
    REQUIRE(picture.size() == 1);
    CHECK(picture[0].header["result"] == SUCCESS);
    CHECK(picture[0].header["reply"]["path"] == "video_1.mp4#thumbnail");
    CHECK(picture[0].header["reply"]["mimetype"] == "image/jpeg");
    CHECK(picture[0].header["reply"]["size"] == 9);
    CHECK(picture[0].payload == rig.agent->pictures["video_1.mp4"]);
    CHECK(rig.agent->picture_roots == std::vector<PrinterFileRoot>{PrinterFileRoot::Timelapse});

    // A file without a picture answers with no bytes.
    const auto none = rig.send(SUB_FILE, 11, {{"paths", {"Cube.gcode#thumbnail"}}});
    REQUIRE(none.size() == 1);
    CHECK(none[0].header["reply"]["size"] == 0);
    CHECK(rig.agent->picture_roots.back() == PrinterFileRoot::GCodes);

    // PrinterFileSystem asks for parts of a Bambu project; each file named gets one answer.
    const auto meta = rig.send(SUB_FILE, 12,
                               {{"zip", true},
                                {"paths", {"Cube.gcode#_rels/.rels", "Cube.gcode#3D/3dmodel.model", "Vase.gcode.3mf#_rels/.rels"}}});
    REQUIRE(meta.size() == 2);
    CHECK(meta[0].header["result"] == CONTINUE);
    CHECK(meta[1].header["result"] == SUCCESS);
    CHECK(meta[0].header["reply"]["path"] == "Cube.gcode");
    CHECK(meta[1].header["reply"]["path"] == "Vase.gcode.3mf");
    CHECK(meta[0].header["reply"]["mimetype"] == "application/json");
    const json fields = json::parse(meta[0].payload);
    CHECK(fields["estimated_time"] == 3725);
    CHECK(fields["filament_weight_total"] == 31.6);
    CHECK(meta[0].header["reply"]["size"] == meta[0].payload.size());
}

TEST_CASE("A downloaded file comes a range at a time, the last with the whole file's checksum", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.list_both();
    rig.agent->contents["video_1.mp4"] = "abcdefghij";

    const auto parts = rig.send(FILE_DOWNLOAD, 20, {{"path", "video_1.mp4"}});
    CHECK(rig.agent->read_sizes == std::vector<std::uint64_t>{10});
    REQUIRE(parts.size() == 3);
    std::string file;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const json& reply = parts[i].header["reply"];
        CHECK(parts[i].header["result"] == (i + 1 < parts.size() ? CONTINUE : SUCCESS));
        CHECK(reply["offset"] == file.size());
        CHECK(reply["size"] == parts[i].payload.size());
        CHECK(reply.contains("file_md5") == (i + 1 == parts.size()));
        file += parts[i].payload;
    }
    CHECK(file == "abcdefghij");
    CHECK(parts[0].header["reply"]["total"] == 10);
    CHECK(parts[2].header["reply"]["total"] == 10);
    CHECK(parts[2].header["reply"]["file_md5"] == "a925576942e94b2ef57a066101b48876");
}

TEST_CASE("A cancelled request goes no further and answers nothing more", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.list_both();
    rig.agent->contents["video_1.mp4"] = "abcdefghij";

    const auto cancel = rig.send(TASK_CANCEL, 30, {{"tasks", {21}}});
    REQUIRE(cancel.size() == 1);
    CHECK(cancel[0].header["result"] == SUCCESS);
    CHECK(cancel[0].header["reply"]["tasks"] == json::array({21}));

    CHECK(rig.send(FILE_DOWNLOAD, 21, {{"path", "video_1.mp4"}}).empty());
}

TEST_CASE("Each file is deleted from the root it was listed in", "[OpcpFileTunnel]")
{
    Rig rig;
    rig.list_both();

    const auto gcode = rig.send(FILE_DEL, 40, {{"paths", {"Cube.gcode"}}});
    REQUIRE(gcode.size() == 1);
    CHECK(gcode[0].header["result"] == SUCCESS);

    const auto video = rig.send(FILE_DEL, 41, {{"paths", {"video_1.mp4"}}});
    REQUIRE(video.size() == 1);
    CHECK(video[0].header["result"] == SUCCESS);
    CHECK(rig.agent->deleted == std::vector<std::pair<PrinterFileRoot, std::string>>{{PrinterFileRoot::GCodes, "Cube.gcode"},
                                                                                     {PrinterFileRoot::Timelapse, "video_1.mp4"}});
}

TEST_CASE("A closed tunnel drops the replies still to come, and an unknown command is refused", "[OpcpFileTunnel]")
{
    Rig rig;
    CHECK(OpcpFileTunnel::is_url(OpcpFileTunnel::url("printer-1")));
    CHECK_FALSE(OpcpFileTunnel::is_url("bambu:///local/192.168.1.2"));

    const auto unknown = rig.send(0x0007, 50, json::object());
    REQUIRE(unknown.size() == 1);
    CHECK(unknown[0].header["result"] == UNSUPPORTED);

    rig.tunnel.close();
    CHECK(rig.send(LIST_INFO, 51, {{"type", "model"}}).empty());
}

TEST_CASE("A folder of the model view lies inside the one above it, and folders come before files", "[OpcpFileTunnel]")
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
    // Files, as before, the most recent first.
    CHECK(new_file < old_file);
}
