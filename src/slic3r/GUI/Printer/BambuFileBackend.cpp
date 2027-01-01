#include "IPrinterFileBackend.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"

#include "StaticBambuLib.hpp"
#include "BambuTunnel.h"

#include "../../Utils/PrinterCommLogger.hpp"

#include <boost/log/trivial.hpp>
#include <ios>
#include <nlohmann/json.hpp>
#include <wx/log.h>
#include <wx/string.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

constexpr int CTRL_TYPE = 0x3001;

enum Command {
    LIST_INFO             = 0x0001,
    SUB_FILE              = 0x0002,
    FILE_DEL              = 0x0003,
    FILE_DOWNLOAD         = 0x0004,
    FILE_UPLOAD           = 0x0005,
    REQUEST_MEDIA_ABILITY = 0x0007,
    NOTIFY_FIRST          = 0x0100,
    LIST_CHANGE_NOTIFY    = 0x0100,
    LIST_RESYNC_NOTIFY    = 0x0101,
    TASK_CANCEL           = 0x1000
};

static_assert(IPrinterFileBackend::stream_end == Bambu_stream_end);
static_assert(IPrinterFileBackend::would_block == Bambu_would_block);

struct SubfileState
{
    struct Slot
    {
        std::string path;
        std::string bytes;
    };

    std::vector<Slot> slots;
    std::string       result;

    std::size_t match(const std::string& path) const
    {
        for (std::size_t i = 0; i < slots.size(); ++i)
            if (slots[i].path == path)
                return i;
        return std::string::npos;
    }
};

class BambuFileBackend final : public IPrinterFileBackend
{
public:
    int open(const std::string& url) override
    {
        s.close();
        s.native = StaticBambuLib::get();
        if (!s.native) {
            PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event(
                "tunnel", "create", {{"url", Slic3r::PrinterCommLogger::redact_url(url)}, {"rc", -2}}));
            return -2;
        }
        int ret = s.native->Bambu_Create(&s.tunnel, url.c_str());
        PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event(
            "tunnel", "create", {{"url", Slic3r::PrinterCommLogger::redact_url(url)}, {"rc", ret}}));
        if (ret == 0) {
            s.native->Bambu_SetLogger(s.tunnel, &Session::dump_log, &s);
            ret = s.native->Bambu_Open(s.tunnel);
            PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event("tunnel", "open", {{"rc", ret}}));
        }
        if (ret != 0)
            s.close();
        return ret;
    }

    int start() override
    {
        if (!s.native)
            return -2;
        return s.native->Bambu_StartStreamEx ? s.native->Bambu_StartStreamEx(s.tunnel, CTRL_TYPE)
                                             : s.native->Bambu_StartStream(s.tunnel, false);
    }

    void close() noexcept override
    {
        s.close();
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
                return prepare_upload(id, req);
            else if constexpr (std::is_same_v<T, files::UploadChunk>)
                return prepare_chunk(id, req);
            else if constexpr (std::is_same_v<T, files::MediaAbility>)
                return prepare_ability(id, req);
            else
                return prepare_cancel(id, req);
        }, request);
    }

    files::Outgoing raw_outgoing(std::string message) const override
    {
        return make_outgoing(std::move(message));
    }

    int read() override
    {
        if (!s.native)
            return -2;
        return s.native->Bambu_ReadSample(s.tunnel, &s.sample);
    }

    bool decode_header(files::Header& header) override
    {
        Bambu_Sample const &sample   = s.sample;
        unsigned char const *end      = sample.buffer + sample.size;
        unsigned char const *json_end = (unsigned char const *) memchr(sample.buffer, '\n', sample.size);
        while (json_end && json_end + 3 < end && json_end[1] != '\n') json_end = (unsigned char const *) memchr(json_end + 2, '\n', end - json_end - 2);
        if (json_end)
            json_end += 2;
        else
            json_end = end;
        std::string msg((char const *) sample.buffer, json_end - sample.buffer);
        nlohmann::json root;
        // OutputDebugStringA(msg.c_str());
        // OutputDebugStringA("\n");
        wxLogInfo("PrinterFileSystem::HandleResponse <<<: \n%s\n", wxString::FromUTF8(msg));
        PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event("tunnel", "response",
                                                {{"header", Slic3r::PrinterCommLogger::body_for_log(msg, 65536)},
                                                 {"payload_bytes", int(end - json_end)}}));
        std::istringstream iss(msg);
        try {
            iss >> root;
            if (!root["result"].is_null()) {
                int seq    = root["sequence"];
                int result = root["result"];
                header.sequence = static_cast<files::RequestId>(seq);
                header.result   = result;
                s.response      = root["reply"];
                s.payload       = json_end;
                return true;
            }
            // Baseline HandleResponse dispatched result-less frames with cmdtype <= 0
            // through the pending callback path; positive notifications were ignored.
            int cmd = root["cmdtype"];
            int seq = root["sequence"];
            nlohmann::json resp = root["notify"];
            if (cmd > 0)
                return false;
            header.sequence = static_cast<files::RequestId>(seq);
            header.result   = 0;
            s.response      = std::move(resp);
            s.payload       = json_end;
            return true;
        } catch (...) {
            return false;
        }
    }

private:
    struct Session
    {
        Session() = default;
        ~Session() { close(); }

        Session(const Session&)            = delete;
        Session& operator=(const Session&) = delete;
        Session(Session&&)                 = delete;
        Session& operator=(Session&&)      = delete;

        void close() noexcept
        {
            if (Bambu_Tunnel handle = std::exchange(tunnel, nullptr)) {
                if (native) {
                    native->Bambu_Close(handle);
                    native->Bambu_Destroy(handle);
                }
            }
            // Drop the lease only after the tunnel has fully stopped using native code.
            native.reset();
            payload  = nullptr;
            response = nlohmann::json();
            sample   = {};
        }

        static void dump_log(void* context, int, tchar const* msg)
        {
            // Logger::context is the Session these calls belong to.
            Session& s = *static_cast<Session*>(context);
#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(info) << "PrinterFileSystem: " << wxString(msg).ToUTF8().data();
#endif
            PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event("tunnel", "bambusource_log",
                                                    {{"msg", Slic3r::PrinterCommLogger::body_for_log(wxString(msg).ToUTF8().data(), 4096)}}));

            if (s.native)
                s.native->Bambu_FreeLogMsg(msg);
        }

        StaticBambuLib::Lease native;
        Bambu_Tunnel     tunnel = nullptr;
        Bambu_Sample     sample{};
        const unsigned char* payload = nullptr;
        nlohmann::json       response;
    };

    std::string encode(int command, std::uint64_t sequence, const nlohmann::json& request, std::string_view payload) const
    {
        nlohmann::json root;
        root["cmdtype"]  = command;
        root["sequence"] = sequence;
        root["req"]      = request;

        std::ostringstream oss;
        oss << root;
        if (!payload.empty()) {
            oss << "\n\n";
            oss.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        }
        return oss.str();
    }

    files::Outgoing make_outgoing(std::string message) const
    {
        auto text = std::make_shared<const std::string>(std::move(message));
        files::Outgoing outgoing;
        outgoing.trace = [text]() {
            // OutputDebugStringA(text->c_str());
            // OutputDebugStringA("\n");
            wxLogInfo("PrinterFileSystem::SendRequest >>>: \n%s\n", wxString::FromUTF8(*text));
            PRINTER_COMM_LOG(Slic3r::PrinterCommLogger::instance().log_event("tunnel", "request",
                                                   Slic3r::PrinterCommLogger::body_for_log(*text, 65536)));
        };
        outgoing.send = [this, text]() -> int {
            if (!s.native)
                return -2;
            return s.native->Bambu_SendMessage(s.tunnel, CTRL_TYPE, text->c_str(), static_cast<int>(text->size()));
        };
        return outgoing;
    }

    files::Prepared make_prepared(files::RequestId id, int command, const nlohmann::json& request, std::string_view payload, files::Unpack unpack) const
    {
        files::Prepared prepared;
        prepared.outgoing = make_outgoing(encode(command, id, request, payload));
        prepared.unpack   = std::move(unpack);
        return prepared;
    }

    const char* payload_data(std::size_t size) const
    {
        return size > 0 ? reinterpret_cast<const char*>(s.payload) : "";
    }

    files::Prepared prepare_list(files::RequestId id, const files::List& request) const
    {
        nlohmann::json req;
        switch (request.type) {
        case files::FileType::Timelapse: req["type"] = "timelapse"; break;
        case files::FileType::Video:     req["type"] = "video"; break;
        case files::FileType::Model:     req["type"] = "model"; break;
        }
        if (!request.storage.empty())
            req["storage"] = request.storage;
        req["api_version"] = 2;
        req["notify"]      = "DETAIL";
        if (!request.directory.empty())
            req["path"] = request.directory;

        const files::FileType type = request.type;
        auto unpack = [this, type]() -> files::Body {
            const nlohmann::json& resp = s.response;
            files::Listing listing;
            const auto truncated_it = resp.find("truncated");
            listing.truncated = truncated_it != resp.end() && truncated_it->is_boolean() && truncated_it->get<bool>();
            nlohmann::json files = resp["file_lists"];
            for (auto& f : files) {
                PrinterFileEntry entry;
                entry.name     = f["name"].get<std::string>();
                entry.path     = f.value("path", "");
                entry.modified = f.value("time", 0);
                entry.size     = f["size"];
                // Baseline returned FILE_TYPE_ERR before decoding is_dir or later entries.
                if (type != files::FileType::Timelapse && entry.path.empty()) {
                    listing.files.push_back(std::move(entry));
                    break;
                }
                entry.is_dir = f.value("is_dir", false);
                listing.files.push_back(std::move(entry));
            }
            return files::Body{std::move(listing)};
        };
        return make_prepared(id, LIST_INFO, req, {}, std::move(unpack));
    }

    files::Unpack make_preview_unpack(std::shared_ptr<SubfileState> state, bool model_metadata) const
    {
        return [this, state, model_metadata]() -> files::Body {
            const nlohmann::json& resp = s.response;
            wxString        mimetype  = resp.value("mimetype", "");
            std::string     thumbnail = resp.value("thumbnail", "");
            std::string     path      = resp.value("path", "");
            std::uint32_t   size      = resp.value("size", 0);
            bool            cont      = resp.value("continue", false);

            files::Preview preview{};
            preview.name = thumbnail;

            const auto n      = model_metadata ? std::string::npos : path.find_last_of('#');
            const auto path2  = n == std::string::npos ? path : path.substr(0, n);
            auto       subpath = n == std::string::npos ? path : path.substr(n + 1);
            preview.path = path2;

            if (size == 0) {
                preview.kind = files::Preview::Kind::Missing;
                return files::Body{preview};
            }

            const std::size_t idx = state->match(path2);
            if (cont) {
                if (idx != std::string::npos)
                    state->slots[idx].bytes.append(payload_data(size), size);
                preview.kind  = files::Preview::Kind::Partial;
                preview.bytes = std::string_view(payload_data(size), size);
                return files::Body{preview};
            }

            std::string_view bytes;
            if (model_metadata) {
                if (idx != std::string::npos) {
                    state->result = state->slots[idx].bytes;
                    state->result.append(payload_data(size), size);
                    bytes = state->result;
                } else {
                    bytes = std::string_view(payload_data(size), size);
                }
            } else {
                if (idx != std::string::npos && !state->slots[idx].bytes.empty()) {
                    state->slots[idx].bytes.append(payload_data(size), size);
                    bytes = state->slots[idx].bytes;
                } else {
                    bytes = std::string_view(payload_data(size), size);
                }
            }

            preview.bytes = bytes;
            preview.mime  = mimetype.utf8_string();
            if (model_metadata) {
                if (mimetype == "application/json") {
                    preview.kind = files::Preview::Kind::Metadata;
                    const std::string bytes_copy(bytes.data(), bytes.size());
                    const nlohmann::json meta = nlohmann::json::parse(bytes_copy, nullptr, false);
                    if (meta.is_object()) {
                        files::CardMetadata card;
                        card.estimated_time  = meta.value("estimated_time", 0L);
                        card.filament_weight = meta.value("filament_weight_total", 0.0);
                        preview.metadata     = card;
                    }
                } else {
                    preview.kind = files::Preview::Kind::ModelArchive;
                }
            } else {
                if (mimetype.empty()) {
                    if (subpath.empty()) subpath = thumbnail;
                    auto dot = subpath.find_last_of('.');
                    if (dot != std::string::npos)
                        mimetype = "image/" + subpath.substr(dot + 1);
                    else if (subpath == "thumbnail")
                        mimetype = "image/jpeg"; // default jpg
                }
                mimetype.Replace("jpg", "jpeg");
                preview.kind = files::Preview::Kind::Image;
                preview.mime = mimetype.utf8_string();
            }
            return files::Body{preview};
        };
    }

    files::Prepared prepare_pictures(files::RequestId id, const files::Pictures& request) const
    {
        nlohmann::json req;
        nlohmann::json arr;
        const bool by_files = !request.items.empty() && request.items.front().key.empty();
        if (by_files) {
            for (const auto& item : request.items)
                arr.push_back(item.file.name);
            req["files"] = arr;
        } else {
            for (const auto& item : request.items)
                arr.push_back(item.file.path + "#" + item.key);
            req["paths"] = arr;
        }
        auto state = std::make_shared<SubfileState>();
        for (const auto& item : request.items)
            state->slots.push_back({item.file.path, {}});
        return make_prepared(id, SUB_FILE, req, {}, make_preview_unpack(state, false));
    }

    files::Prepared prepare_metadata(files::RequestId id, const files::Metadata& request) const
    {
        nlohmann::json req;
        nlohmann::json arr;
        for (const auto& path : request.paths) {
            arr.push_back(path + "#_rels/.rels");
            arr.push_back(path + "#3D/3dmodel.model");
            arr.push_back(path + "#Metadata/model_settings.config");
            arr.push_back(path + "#Metadata/slice_info.config");
            arr.push_back(path + "#Metadata/project_settings.config");
        }
        req["paths"] = arr;
        req["zip"]   = true;
        auto state = std::make_shared<SubfileState>();
        for (const auto& path : request.paths)
            state->slots.push_back({path, {}});
        return make_prepared(id, SUB_FILE, req, {}, make_preview_unpack(state, true));
    }

    files::Prepared prepare_model(files::RequestId id, const files::FetchModel& request) const
    {
        nlohmann::json req;
        nlohmann::json arr;
        arr.push_back(request.path + "#_rels/.rels");
        arr.push_back(request.path + "#3D/3dmodel.model");
        arr.push_back(request.path + "#Metadata/model_settings.config");
        arr.push_back(request.path + "#Metadata/slice_info.config");
        arr.push_back(request.path + "#Metadata/project_settings.config");
        for (const auto& thumbnail : request.plate_thumbnails)
            arr.push_back(request.path + "#" + thumbnail);
        req["paths"] = arr;
        req["zip"]   = true;

        auto unpack = [this]() -> files::Body {
            const nlohmann::json& resp = s.response;
            std::uint32_t size = resp["size"];
            files::ModelData data;
            if (size > 0)
                data.bytes = std::string_view(payload_data(size), size);
            return files::Body{std::move(data)};
        };
        return make_prepared(id, SUB_FILE, req, {}, std::move(unpack));
    }

    files::Prepared prepare_download(files::RequestId id, const files::Download& request) const
    {
        nlohmann::json req;
        if (request.file.path.empty())
            req["file"] = request.file.name;
        else
            req["path"] = request.file.path;

        auto unpack = [this]() -> files::Body {
            const nlohmann::json& resp = s.response;
            files::DownloadChunk chunk;
            std::size_t size = resp.value("size", 0);
            chunk.offset = resp["offset"];
            chunk.total  = resp["total"];
            chunk.bytes  = std::string_view(payload_data(size), size);
            if (chunk.offset + static_cast<std::int64_t>(size) >= chunk.total) {
                try {
                    const auto md5_it = resp.find("file_md5");
                    if (md5_it == resp.end())
                        chunk.checksum_error = true;
                    else {
                        std::string md5 = *md5_it;
                        chunk.checksum  = std::move(md5);
                    }
                } catch (...) {
                    chunk.checksum_error = true;
                }
            }
            return files::Body{std::move(chunk)};
        };
        return make_prepared(id, FILE_DOWNLOAD, req, {}, std::move(unpack));
    }

    files::Prepared prepare_remove(files::RequestId id, const files::Remove& request) const
    {
        nlohmann::json req;
        nlohmann::json arr;
        for (const auto& file : request.files)
            arr.push_back(file);
        if (request.by_path)
            req["paths"] = arr;
        else
            req["delete"] = arr;

        auto unpack = []() -> files::Body { return files::Body{std::monostate{}}; };
        return make_prepared(id, FILE_DEL, req, {}, std::move(unpack));
    }

    files::Unpack make_upload_ready_unpack() const
    {
        return [this]() -> files::Body {
            const nlohmann::json& resp = s.response;
            files::UploadReady ready;
            ready.chunk_kib = resp["chunk_size"];
            ready.offset    = resp["offset"];
            return files::Body{std::move(ready)};
        };
    }

    files::Prepared prepare_upload(files::RequestId id, const files::BeginUpload& request) const
    {
        nlohmann::json req;
        req["type"]    = "model";
        req["storage"] = request.storage;
        req["path"]    = request.path;
        req["total"]   = request.total;
        return make_prepared(id, FILE_UPLOAD, req, {}, make_upload_ready_unpack());
    }

    files::Prepared prepare_chunk(files::RequestId id, const files::UploadChunk& request) const
    {
        nlohmann::json req;
        req["frag_id"] = request.fragment;
        req["offset"]  = request.offset;
        req["size"]    = static_cast<std::int32_t>(request.bytes.size());
        if (request.checksum)
            req["file_md5"] = *request.checksum;
        return make_prepared(id, FILE_UPLOAD, req, std::string_view(request.bytes), make_upload_ready_unpack());
    }

    files::Prepared prepare_ability(files::RequestId id, const files::MediaAbility& request) const
    {
        nlohmann::json req;
        req["peer"]        = "studio";
        req["api_version"] = request.api_version;

        auto unpack = [this]() -> files::Body {
            nlohmann::json ability_list = s.response["storage"];
            files::StorageList list;
            list.storage = ability_list.get<files::Strings>();
            return files::Body{std::move(list)};
        };
        return make_prepared(id, REQUEST_MEDIA_ABILITY, req, {}, std::move(unpack));
    }

    files::Prepared prepare_cancel(files::RequestId id, const files::Cancel& request) const
    {
        nlohmann::json req;
        nlohmann::json arr;
        for (auto task : request.tasks)
            arr.push_back(task);
        req["tasks"] = arr;

        auto unpack = [this]() -> files::Body {
            nlohmann::json tasks = s.response["tasks"];
            files::Cancelled cancelled;
            for (auto& f : tasks)
                cancelled.tasks.push_back(f);
            return files::Body{std::move(cancelled)};
        };
        return make_prepared(id, TASK_CANCEL, req, {}, std::move(unpack));
    }

    Session s;
};

} // namespace

std::unique_ptr<IPrinterFileBackend> make_printer_file_backend()
{
    return std::make_unique<BambuFileBackend>();
}

}} // namespace Slic3r::GUI
