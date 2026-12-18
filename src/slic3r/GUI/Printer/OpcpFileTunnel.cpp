#include "OpcpFileTunnel.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <memory>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <slic3r/GUI/Printer/PrinterFileSystem.h>
#include <string>
#include <slic3r/GUI/Printer/BambuTunnel.h>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

using nlohmann::json;
using FS = PrinterFileSystem;

namespace {

constexpr char URL_PREFIX[] = "opcp:///";

// A reply of the file protocol: its header, then, after a blank line, its payload.
std::string frame(std::uint32_t sequence, int result, const json& reply, const std::string& payload = {})
{
    std::string text = json{{"result", result}, {"sequence", sequence}, {"reply", reply}}.dump();
    if (!payload.empty()) {
        text += "\n\n";
        text += payload;
    }
    return text;
}

// G-code, projects and the directories that hold them in `gcodes`; every file in `timelapse`, whose
// listing holds only the videos.
bool is_listed(PrinterFileRoot root, const PrinterFileEntry& entry)
{
    if (root == PrinterFileRoot::Timelapse)
        return !entry.is_dir;
    return entry.is_dir || boost::iends_with(entry.path, ".gcode") || boost::iends_with(entry.path, ".3mf");
}

// PrinterFileSystem decodes a picture by the MIME type its reply names.
std::string image_type(const std::string& image)
{
    if (boost::starts_with(image, "\x89PNG"))
        return "image/png";
    if (boost::starts_with(image, "\xFF\xD8"))
        return "image/jpeg";
    return {};
}

std::vector<std::string> string_list(const json& request, const char* key)
{
    std::vector<std::string> list;
    if (const auto it = request.find(key); it != request.end() && it->is_array())
        for (const auto& item : *it)
            if (item.is_string())
                list.push_back(item.get<std::string>());
    return list;
}

// The file a part path names: `<path>#<part>`.
std::string file_of(const std::string& part_path) { return part_path.substr(0, part_path.rfind('#')); }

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

} // namespace

struct OpcpFileTunnelState
{
    struct File
    {
        PrinterFileRoot root = PrinterFileRoot::GCodes;
        std::uint64_t   size = 0;
    };

    std::string                    dev_id;
    std::shared_ptr<IPrinterAgent> agent;

    std::mutex                  mutex;
    std::deque<std::string>     replies;
    std::set<std::uint32_t>     cancelled;
    // The files of each root's latest listing, by path: which root a later request reads, and
    // a download's size. The listings never share a path, as their file types differ.
    std::map<std::string, File> files;
    bool                        closed = false;

    void reply(std::string text)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!closed)
            replies.push_back(std::move(text));
    }
    bool stopped(std::uint32_t sequence)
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

namespace {

using State = std::shared_ptr<OpcpFileTunnelState>;

// The agent reports a failure through its callback too, except an agent without file calls,
// which only returns an error. A step answers once either way.
using Once = std::shared_ptr<std::atomic_bool>;
Once make_once() { return std::make_shared<std::atomic_bool>(false); }

// The entries of a directory a listing has read so far, page by page, each path once: a file added or
// removed between two pages can move an entry from one page to the next (OPCP 07, Listing a directory).
struct Listing
{
    std::vector<PrinterFileEntry> entries;
    std::set<std::string>         paths;
};

// The most entries a listing reads; a directory that holds more shows the newest of them and says the
// list is cut short.
constexpr std::size_t MAX_LISTED_ENTRIES = 5000;

void answer_listing(const State& state, std::uint32_t sequence, PrinterFileRoot root, const std::vector<PrinterFileEntry>& entries, bool truncated)
{
    json list = json::array();
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        for (auto it = state->files.begin(); it != state->files.end();)
            it = it->second.root == root ? state->files.erase(it) : std::next(it);
        for (const PrinterFileEntry& entry : entries) {
            if (!is_listed(root, entry))
                continue;
            if (!entry.is_dir)
                state->files[entry.path] = {root, entry.size};
            list.push_back({{"name", entry.name}, {"path", entry.path}, {"time", entry.modified}, {"size", entry.size}, {"is_dir", entry.is_dir}});
        }
    }
    state->reply(frame(sequence, FS::SUCCESS, {{"file_lists", list}, {"truncated", truncated}}));
}

// Reads the page of the directory from `offset`, and the pages after it while the printer leaves
// entries out, then answers with the whole directory. A page that brings no entry not read before
// ends the listing as cut short, as from a printer that ignores the offset.
void list_page(const State& state, std::uint32_t sequence, PrinterFileRoot root, const std::string& path,
               const std::shared_ptr<Listing>& listing, std::size_t offset)
{
    const Once once = make_once();
    const int  sent = state->agent->list_printer_files(state->dev_id, root, path, offset,
        [state, sequence, root, path, listing, offset, once](int result, std::vector<PrinterFileEntry> page, bool truncated) {
            if (once->exchange(true) || state->stopped(sequence))
                return;
            if (result != BAMBU_NETWORK_SUCCESS) {
                // A later page that fails leaves the pages read so far, cut short.
                if (offset == 0)
                    state->reply(frame(sequence, FS::ERROR_PIPE, json::object()));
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
        });
    if (sent != BAMBU_NETWORK_SUCCESS && !once->exchange(true)) {
        if (offset == 0)
            state->reply(frame(sequence, FS::ERROR_PIPE, json::object()));
        else
            answer_listing(state, sequence, root, listing->entries, true);
    }
}

void list_files(const State& state, std::uint32_t sequence, const json& request)
{
    const std::string type = request.value("type", "");
    if (type != "timelapse" && type != "model") {
        state->reply(frame(sequence, FS::SUCCESS, {{"file_lists", json::array()}}));
        return;
    }
    const PrinterFileRoot root = type == "timelapse" ? PrinterFileRoot::Timelapse : PrinterFileRoot::GCodes;
    // The model listing shows one directory of `gcodes` at a time; the videos are all at the top.
    const std::string path = root == PrinterFileRoot::GCodes ? request.value("path", "") : std::string();
    list_page(state, sequence, root, path, std::make_shared<Listing>(), 0);
}

// One part of a reply that comes in several, as a picture or the metadata of one file:
// `answer` takes its header and payload.
using Answer = std::function<void(json reply, std::string payload)>;
using Part   = std::function<void(const State& state, Answer answer)>;

// Every part but the last goes out with CONTINUE; each is asked for once the one before is answered.
void answer_parts(const State& state, std::uint32_t sequence, std::shared_ptr<const std::vector<Part>> parts, std::size_t index)
{
    if (state->stopped(sequence))
        return;
    (*parts)[index](state, [state, sequence, parts, index](json reply, std::string payload) {
        const bool last = index + 1 == parts->size();
        state->reply(frame(sequence, last ? FS::SUCCESS : FS::CONTINUE, reply, payload));
        if (!last)
            answer_parts(state, sequence, parts, index + 1);
    });
}

// The picture of a G-code file or of a timelapse video. A file without one answers with no
// bytes, which PrinterFileSystem reads as such.
Part picture_part(const std::string& path)
{
    return [path](const State& state, Answer answer) {
        const Once once   = make_once();
        auto       finish = [path, answer, once](std::string image) {
            if (once->exchange(true))
                return;
            json reply{{"path", path + "#thumbnail"}, {"size", image.size()}};
            if (const std::string type = image_type(image); !type.empty())
                reply["mimetype"] = type;
            answer(std::move(reply), std::move(image));
        };
        const int sent = state->agent->get_printer_file_thumbnail(state->dev_id, state->find(path).root, path,
            [finish](int result, std::string image) { finish(result == BAMBU_NETWORK_SUCCESS ? std::move(image) : std::string()); });
        if (sent != BAMBU_NETWORK_SUCCESS)
            finish({});
    };
}

// A G-code file's metadata, in the fields of OPCP's `files.metadata` that a card shows:
// PrinterFileSystem::ParseMetadata reads them.
Part metadata_part(const std::string& path)
{
    return [path](const State& state, Answer answer) {
        const Once once   = make_once();
        auto       finish = [path, answer, once](int result, PrinterFileMetadata meta) {
            if (once->exchange(true))
                return;
            std::string payload;
            if (result == BAMBU_NETWORK_SUCCESS)
                payload = json{{"estimated_time", meta.estimated_time}, {"filament_weight_total", meta.filament_weight}}.dump();
            answer({{"path", path}, {"size", payload.size()}, {"mimetype", "application/json"}}, std::move(payload));
        };
        if (state->agent->get_printer_file_metadata(state->dev_id, path, finish) != BAMBU_NETWORK_SUCCESS)
            finish(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED, {});
    };
}

// Parts of files: `<path>#thumbnail` is a file's picture. A request with `zip` asks for parts of a
// Bambu project, and is answered with the metadata of each file it names instead. Any other part
// has no bytes.
void read_parts(const State& state, std::uint32_t sequence, const json& request)
{
    auto parts = std::make_shared<std::vector<Part>>();
    if (request.value("zip", false)) {
        std::vector<std::string> files;
        for (const std::string& part_path : string_list(request, "paths"))
            if (const std::string file = file_of(part_path); std::find(files.begin(), files.end(), file) == files.end())
                files.push_back(file);
        for (const std::string& file : files)
            parts->push_back(metadata_part(file));
    } else {
        for (const std::string& part_path : string_list(request, "paths")) {
            if (boost::ends_with(part_path, "#thumbnail"))
                parts->push_back(picture_part(file_of(part_path)));
            else
                parts->push_back([part_path](const State&, Answer answer) { answer({{"path", part_path}, {"size", 0}}, {}); });
        }
    }
    if (parts->empty())
        state->reply(frame(sequence, FS::SUCCESS, json::object()));
    else
        answer_parts(state, sequence, parts, 0);
}

// A whole file, a range at a time. Each range goes out once the next one has arrived, so the last
// goes out with the checksum of the whole file, which PrinterFileSystem checks.
void download_file(const State& state, std::uint32_t sequence, const json& request)
{
    const std::string path = request.value("path", "");
    const auto        file = state->find(path);
    struct Progress
    {
        Md5                                                   md5;
        std::optional<std::pair<std::uint64_t, std::string>> held;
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
            state->reply(frame(sequence, FS::CONTINUE, {{"offset", held_offset}, {"size", held_bytes.size()}, {"total", total}}, held_bytes));
        }
        progress->held.emplace(offset, std::move(bytes));
        return true;
    };
    const Once once = make_once();
    auto       done = [state, sequence, progress, once](int result) {
        if (once->exchange(true) || state->stopped(sequence))
            return;
        if (result != BAMBU_NETWORK_SUCCESS) {
            state->reply(frame(sequence, result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED ? FS::PRINTER_UPDATE_REQUIRED : FS::ERROR_PIPE,
                               json::object()));
            return;
        }
        if (!progress->held)
            progress->held.emplace(0, std::string()); // an empty file
        const auto& [offset, bytes] = *progress->held;
        state->reply(frame(sequence, FS::SUCCESS,
                           {{"offset", offset}, {"size", bytes.size()}, {"total", offset + bytes.size()}, {"file_md5", progress->md5.hex()}},
                           bytes));
    };
    if (state->agent->read_printer_file(state->dev_id, file.root, path, file.size, chunk, done) != BAMBU_NETWORK_SUCCESS)
        done(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
}

// Deletes the files one after another, each from the root its listing came from, and answers once,
// with the first failure.
void delete_files(const State& state, std::uint32_t sequence, std::shared_ptr<const std::vector<std::string>> paths, std::size_t index,
                  int failure)
{
    if (index == paths->size() || state->stopped(sequence)) {
        state->reply(frame(sequence, failure, json::object()));
        return;
    }
    const std::string& path = (*paths)[index];
    const Once once = make_once();
    auto       next = [state, sequence, paths, index, failure, once](int result) {
        if (once->exchange(true))
            return;
        if (result == BAMBU_NETWORK_SUCCESS) {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->files.erase((*paths)[index]);
        }
        delete_files(state, sequence, paths, index + 1, failure ? failure : result == BAMBU_NETWORK_SUCCESS ? FS::SUCCESS : FS::ERROR_PIPE);
    };
    if (state->agent->delete_printer_file(state->dev_id, state->find(path).root, path, next) != BAMBU_NETWORK_SUCCESS)
        next(BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED);
}

void cancel_tasks(const State& state, std::uint32_t sequence, const json& request)
{
    json tasks = json::array();
    if (const auto it = request.find("tasks"); it != request.end() && it->is_array()) {
        std::lock_guard<std::mutex> lock(state->mutex);
        for (const auto& task : *it)
            if (task.is_number_unsigned()) {
                state->cancelled.insert(task.get<std::uint32_t>());
                tasks.push_back(task);
            }
    }
    state->reply(frame(sequence, FS::SUCCESS, {{"tasks", tasks}}));
}

} // namespace

std::string OpcpFileTunnel::url(const std::string& dev_id) { return URL_PREFIX + dev_id; }

bool OpcpFileTunnel::is_url(const std::string& url) { return boost::starts_with(url, URL_PREFIX); }

OpcpFileTunnel::OpcpFileTunnel(std::string dev_id, std::shared_ptr<IPrinterAgent> agent) : m_state(std::make_shared<OpcpFileTunnelState>())
{
    m_state->dev_id = std::move(dev_id);
    m_state->agent  = std::move(agent);
}

OpcpFileTunnel::~OpcpFileTunnel() { close(); }

void OpcpFileTunnel::send_message(const std::string& message)
{
    const json envelope = json::parse(message.substr(0, message.find("\n\n")), nullptr, false);
    if (!envelope.is_object())
        return;
    const auto sequence = envelope.value("sequence", std::uint32_t(0));
    json       request  = envelope.value("req", json::object());
    if (!request.is_object())
        request = json::object();
    try {
        switch (envelope.value("cmdtype", 0)) {
        case FS::LIST_INFO: list_files(m_state, sequence, request); break;
        case FS::SUB_FILE: read_parts(m_state, sequence, request); break;
        case FS::FILE_DOWNLOAD: download_file(m_state, sequence, request); break;
        case FS::FILE_DEL: {
            auto paths = std::make_shared<std::vector<std::string>>(string_list(request, "paths"));
            delete_files(m_state, sequence, paths, 0, FS::SUCCESS);
            break;
        }
        case FS::TASK_CANCEL: cancel_tasks(m_state, sequence, request); break;
        default: m_state->reply(frame(sequence, FS::API_VERSION_UNSUPPORT, json::object())); break;
        }
    } catch (const std::exception&) {
        m_state->reply(frame(sequence, FS::ERROR_JSON, json::object()));
    }
}

int OpcpFileTunnel::read_sample(Bambu_Sample& sample)
{
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if (m_state->replies.empty())
            return Bambu_would_block;
        m_sample = std::move(m_state->replies.front());
        m_state->replies.pop_front();
    }
    sample        = {};
    sample.buffer = reinterpret_cast<const unsigned char*>(m_sample.data());
    sample.size   = int(m_sample.size());
    return Bambu_success;
}

void OpcpFileTunnel::close()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->closed = true;
    m_state->replies.clear();
}

const BambuLib& OpcpFileTunnel::library()
{
    static const BambuLib lib = [] {
        BambuLib calls{};
        calls.Bambu_Create = [](Bambu_Tunnel* tunnel, char const* url) -> int {
            const std::string text  = url ? url : "";
            NetworkAgent*     agent = is_url(text) ? wxGetApp().getAgent() : nullptr;
            auto              files = agent ? agent->get_printer_agent() : nullptr;
            if (!files)
                return -1;
            *tunnel = new OpcpFileTunnel(text.substr(sizeof(URL_PREFIX) - 1), std::move(files));
            return 0;
        };
        calls.Bambu_SetLogger     = [](Bambu_Tunnel, Logger, void*) {};
        calls.Bambu_Open          = [](Bambu_Tunnel) -> int { return 0; };
        calls.Bambu_StartStream   = [](Bambu_Tunnel, bool) -> int { return 0; };
        calls.Bambu_StartStreamEx = [](Bambu_Tunnel, int) -> int { return 0; };
        calls.Bambu_SendMessage   = [](Bambu_Tunnel tunnel, int, char const* data, int length) -> int {
            static_cast<OpcpFileTunnel*>(tunnel)->send_message(std::string(data, std::size_t(length)));
            return 0;
        };
        calls.Bambu_ReadSample = [](Bambu_Tunnel tunnel, Bambu_Sample* sample) -> int {
            return static_cast<OpcpFileTunnel*>(tunnel)->read_sample(*sample);
        };
        calls.Bambu_Close     = [](Bambu_Tunnel tunnel) { static_cast<OpcpFileTunnel*>(tunnel)->close(); };
        calls.Bambu_Destroy   = [](Bambu_Tunnel tunnel) { delete static_cast<OpcpFileTunnel*>(tunnel); };
        calls.Bambu_FreeLogMsg = [](tchar const*) {};
        return calls;
    }();
    return lib;
}

}} // namespace Slic3r::GUI
