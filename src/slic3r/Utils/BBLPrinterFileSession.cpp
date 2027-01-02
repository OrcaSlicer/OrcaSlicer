#include "BBLPrinterFileSession.hpp"

#include "PrinterAgentErrors.hpp"
#include "IPrinterFileOperations.hpp"
#include "BBLPrinterTransport.hpp"
#include "PrinterCommLogger.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Printer/StaticBambuLib.hpp"

#include <boost/log/trivial.hpp>

#include <slic3r/GUI/Printer/BambuTunnel.h>
#include <ios>
#include <functional>
#include <libslic3r/Semver.hpp>
#include <wx/app.h>
#include <wx/log.h>
#include <wx/string.h>
#include <wx/thread.h>

#include <openssl/evp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr int CTRL_TYPE = 0x3001;

constexpr int FILE_LIST_INFO             = 0x0001;
constexpr int FILE_SUB_FILE              = 0x0002;
constexpr int FILE_DEL                   = 0x0003;
constexpr int FILE_DOWNLOAD              = 0x0004;
constexpr int FILE_TASK_CANCEL           = 0x1000;

constexpr int FILE_RESULT_CONTINUE = 1;

constexpr int FILE_ERROR_JSON               = 2;
constexpr int FILE_ERROR_PIPE               = 3;
constexpr int FILE_ERROR_CANCEL             = 4;
constexpr int FILE_ERROR_RES_BUSY           = 5;
constexpr int FILE_ERROR_TIME_OUT           = 6;
constexpr int FILE_NO_EXIST                 = 10;
constexpr int FILE_TYPE_ERR                 = 16;
constexpr int FILE_OPEN_ERR                 = 13;
constexpr int FILE_CHECK_ERR                = 15;
constexpr int FILE_MD5_COMPARE_ERR          = 23;
constexpr int FILE_SEND_ERR                 = 25;

int map_file_result(int code)
{
    switch (code) {
    case 0: return BAMBU_NETWORK_SUCCESS;
    case FILE_NO_EXIST: return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
    case FILE_CHECK_ERR:
    case FILE_MD5_COMPARE_ERR: return BAMBU_NETWORK_ERR_CHECK_MD5_FAILED;
    case FILE_ERROR_CANCEL: return BAMBU_NETWORK_ERR_CANCELED;
    case FILE_ERROR_PIPE:
    case FILE_ERROR_TIME_OUT: return BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    case FILE_OPEN_ERR: return BAMBU_NETWORK_ERR_OPEN_FILE_FAILED;
    case FILE_SEND_ERR: return BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED;
    case FILE_TYPE_ERR: return ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE;
    case FILE_ERROR_JSON: return BAMBU_NETWORK_ERR_INVALID_RESULT;
    case FILE_ERROR_RES_BUSY:
    default: return ORCA_NETWORK_ERR_REQUEST_FAILED;
    }
}

char ascii_lower_char(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
}

bool ascii_iequals(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (ascii_lower_char(static_cast<unsigned char>(a[i])) != ascii_lower_char(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

bool iends_with(const std::string& text, const char* suffix)
{
    const std::size_t n = std::strlen(suffix);
    if (text.size() < n)
        return false;
    for (std::size_t i = 0; i < n; ++i)
        if (ascii_lower_char(static_cast<unsigned char>(text[text.size() - n + i])) !=
            ascii_lower_char(static_cast<unsigned char>(suffix[i])))
            return false;
    return true;
}

bool is_listed(PrinterFileRoot root, const PrinterFileEntry& entry)
{
    if (root == PrinterFileRoot::Timelapse)
        return !entry.is_dir;
    return entry.is_dir || iends_with(entry.path, ".gcode") || iends_with(entry.path, ".3mf");
}

class Md5
{
public:
    Md5() : m_ctx(EVP_MD_CTX_new())
    {
        if (m_ctx)
            EVP_DigestInit_ex(m_ctx, EVP_md5(), nullptr);
    }
    ~Md5()
    {
        if (m_ctx)
            EVP_MD_CTX_free(m_ctx);
    }
    Md5(const Md5&)            = delete;
    Md5& operator=(const Md5&) = delete;

    void add(const char* data, std::size_t size)
    {
        if (m_ctx && size > 0)
            EVP_DigestUpdate(m_ctx, data, size);
    }

    std::string hex()
    {
        if (!m_ctx)
            return {};
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int  length = 0;
        EVP_DigestFinal_ex(m_ctx, digest, &length);
        static const char digits[] = "0123456789abcdef";
        std::string       text;
        text.reserve(length * 2);
        for (unsigned int i = 0; i < length; ++i) {
            text += digits[digest[i] >> 4];
            text += digits[digest[i] & 15];
        }
        return text;
    }

private:
    EVP_MD_CTX* m_ctx = nullptr;
};

// The tunnel handle and its static library binding, private to this file.
struct NativeTunnel
{
    NativeTunnel() : native(StaticBambuLib::get(&native)) {}
    ~NativeTunnel()
    {
        close();
        StaticBambuLib::forget(&native);
    }

    NativeTunnel(const NativeTunnel&)            = delete;
    NativeTunnel& operator=(const NativeTunnel&) = delete;

    int open(const std::string& url)
    {
        int ret = native.Bambu_Create(&tunnel, url.c_str());
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
            "tunnel", "create", {{"url", PrinterCommLogger::redact_url(url)}, {"rc", ret}}));
        if (ret == 0) {
            native.Bambu_SetLogger(tunnel, &NativeTunnel::dump_log, this);
            ret = native.Bambu_Open(tunnel);
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("tunnel", "open", {{"rc", ret}}));
            if (ret != 0)
                close();
        }
        return ret;
    }

    int start()
    {
        return native.Bambu_StartStreamEx ? native.Bambu_StartStreamEx(tunnel, CTRL_TYPE)
                                          : native.Bambu_StartStream(tunnel, false);
    }

    int send(const std::string& message)
    {
        return tunnel ? native.Bambu_SendMessage(tunnel, CTRL_TYPE, message.c_str(), static_cast<int>(message.size())) : -1;
    }

    int read()
    {
        sample = {};
        return tunnel ? native.Bambu_ReadSample(tunnel, &sample) : 1;
    }

    void close() noexcept
    {
        if (Bambu_Tunnel handle = std::exchange(tunnel, nullptr)) {
            native.Bambu_Close(handle);
            native.Bambu_Destroy(handle);
        }
        sample = {};
    }

    const Bambu_Sample& last_sample() const { return sample; }

    BambuLib native;
    Bambu_Tunnel tunnel = nullptr;
    Bambu_Sample sample{};

private:
    static void dump_log(void* context, int, tchar const* msg)
    {
        NativeTunnel& s = *static_cast<NativeTunnel*>(context);
        // The vendor logger can contain full endpoints, credentials and private payloads. Keep only
        // the redacted capture entry (never the plain console log) and always release the message.
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
            "tunnel", "bambusource_log",
            {{"msg", PrinterCommLogger::body_for_log(wxString(msg).ToUTF8().data(), 4096)}}));
        s.native.Bambu_FreeLogMsg(msg);
    }
};

struct NativeFileFrame
{
    std::string_view header;
    std::string_view payload;
};

// Splits one native sample at the two-byte header delimiter. A sample without the delimiter is a
// JSON-only frame with no payload, including one ending in a lone newline.
NativeFileFrame split_native_file_frame(std::string_view sample)
{
    const std::size_t delimiter = sample.find("\n\n");
    if (delimiter == std::string_view::npos)
        return {sample, sample.substr(sample.size())};
    const std::size_t header_size = delimiter + 2;
    return {sample.substr(0, header_size), sample.substr(header_size)};
}

std::string encode_request(int command, std::uint32_t sequence, const nlohmann::json& request, const std::string& payload)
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

bool json_to_int64(const nlohmann::json& value, std::int64_t& out)
{
    if (value.is_number_unsigned()) {
        try {
            const std::uint64_t raw = value.get<std::uint64_t>();
            if (raw > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                return false;
            out = static_cast<std::int64_t>(raw);
            return true;
        } catch (...) {
            return false;
        }
    }
    if (value.is_number_integer()) {
        try {
            out = value.get<std::int64_t>();
            return true;
        } catch (...) {
            return false;
        }
    }
    if (value.is_number_float()) {
        try {
            const double raw = value.get<double>();
            if (!std::isfinite(raw) || raw < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
                raw > static_cast<double>(std::numeric_limits<std::int64_t>::max()))
                return false;
            if (std::trunc(raw) != raw)
                return false;
            out = static_cast<std::int64_t>(raw);
            return true;
        } catch (...) {
            return false;
        }
    }
    return false;
}

bool json_to_uint64(const nlohmann::json& value, std::uint64_t& out)
{
    if (value.is_number_unsigned()) {
        try {
            out = value.get<std::uint64_t>();
            return true;
        } catch (...) {
            return false;
        }
    }
    if (value.is_number_integer()) {
        try {
            const std::int64_t raw = value.get<std::int64_t>();
            if (raw < 0)
                return false;
            out = static_cast<std::uint64_t>(raw);
            return true;
        } catch (...) {
            return false;
        }
    }
    if (value.is_number_float()) {
        try {
            const double raw = value.get<double>();
            if (!std::isfinite(raw) || raw < 0.0 || raw >= 18446744073709551616.0)
                return false;
            if (std::trunc(raw) != raw)
                return false;
            out = static_cast<std::uint64_t>(raw);
            return true;
        } catch (...) {
            return false;
        }
    }
    return false;
}

bool parse_metadata_json(const std::string& bytes, PrinterFileMetadata& meta)
{
    const nlohmann::json doc = nlohmann::json::parse(bytes, nullptr, false);
    if (doc.is_discarded() || !doc.is_object())
        return false;
    if (const auto it = doc.find("estimated_time"); it != doc.end()) {
        std::int64_t value = 0;
        if (json_to_int64(*it, value) && value >= 0 && value <= std::numeric_limits<int>::max())
            meta.estimated_time = static_cast<int>(value);
    }
    static const auto number_field = [](const nlohmann::json& object, const char* key, double& out) {
        const auto it = object.find(key);
        if (it == object.end() || !it->is_number())
            return false;
        try {
            const double value = it->get<double>();
            if (!std::isfinite(value))
                return false;
            out = value;
            return true;
        } catch (...) {
            return false;
        }
    };
    number_field(doc, "filament_total", meta.filament_total);
    number_field(doc, "filament_weight_total", meta.filament_weight);
    if (const auto it = doc.find("plates"); it != doc.end() && it->is_array())
        for (const nlohmann::json& plate : *it) {
            std::int64_t value = 0;
            if (json_to_int64(plate, value) && value >= 1 && value <= std::numeric_limits<int>::max())
                meta.plates.push_back(static_cast<int>(value));
        }
    if (const auto it = doc.find("title"); it != doc.end() && it->is_string())
        meta.title = it->get<std::string>();
    if (const auto it = doc.find("thumbnail"); it != doc.end() && it->is_string())
        meta.thumbnail = it->get<std::string>();
    if (const auto it = doc.find("plate_thumbnails"); it != doc.end() && it->is_array())
        for (const nlohmann::json& thumbnail : *it)
            if (thumbnail.is_string())
                meta.plate_thumbnails.push_back(thumbnail.get<std::string>());
    return true;
}

using PostFn = std::function<void(std::function<void()>)>;

struct FileOperation
{
    virtual ~FileOperation() = default;

    virtual int  on_frame(int header_result, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) = 0;
    // Prepares the native error outcome; the session finishes the operation after reacquiring its
    // ownership lock and checking whether a reset or shutdown canceled it.
    virtual void on_error(int, const nlohmann::json&) {}
    virtual void finish(int result) = 0;

    std::atomic<bool> finished{false};
};

struct ListOperation final : FileOperation
{
    PrinterFileRoot               root;
    std::size_t                   offset = 0;
    PrinterFileListFn             callback;
    PostFn                        post;
    std::vector<PrinterFileEntry> entries;
    bool                          truncated = false;

    int on_frame(int, const nlohmann::json& resp, const unsigned char*, std::size_t) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!BBLPrinterFileSession::decode_file_list(resp, root, offset, entries, truncated))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        return 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        auto files = std::move(entries);
        const bool trunc = truncated;
        auto cb = std::move(callback);
        post([cb = std::move(cb), result, files = std::move(files), trunc]() mutable {
            if (cb)
                cb(result, std::move(files), trunc);
        });
    }
};

struct ThumbnailOperation final : FileOperation
{
    PrinterFileThumbnailFn callback;
    PostFn                 post;
    std::string            slot;
    std::string            image;

    int on_frame(int, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!resp.is_object())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::int64_t size = 0;
        if (const auto size_it = resp.find("size"); size_it != resp.end()) {
            if (!json_to_int64(*size_it, size) || size < 0)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
        }
        if (static_cast<std::size_t>(size) > payload_len)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        bool cont = false;
        if (const auto cont_it = resp.find("continue"); cont_it != resp.end()) {
            if (!cont_it->is_boolean())
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            cont = cont_it->get<bool>();
        }
        if (size == 0) {
            image.clear();
            return 0;
        }
        if (cont) {
            slot.append(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
            return FILE_RESULT_CONTINUE;
        }
        if (!slot.empty()) {
            slot.append(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
            image = std::move(slot);
            slot.clear();
        } else {
            image.assign(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
        }
        return 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        auto bytes = result == 0 ? std::move(image) : std::string();
        auto cb = std::move(callback);
        post([cb = std::move(cb), result, bytes = std::move(bytes)]() mutable {
            if (cb)
                cb(result, std::move(bytes));
        });
    }
};

struct MetadataOperation final : FileOperation
{
    std::vector<std::string>      requested;
    bool                          batch = false;
    PrinterFileMetadataFn         single_callback;
    PrinterFileMetadataBatchFn    batch_callback;
    PostFn                        post;
    std::map<std::string, PrinterFileMetadata> metadata_by_path;
    std::map<std::string, std::string>         slots;

    int on_frame(int header_result, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!resp.is_object())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::int64_t size = 0;
        if (const auto size_it = resp.find("size"); size_it != resp.end()) {
            if (!json_to_int64(*size_it, size) || size < 0)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
        }
        if (static_cast<std::size_t>(size) > payload_len)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::string mimetype;
        if (const auto mime_it = resp.find("mimetype"); mime_it != resp.end() && mime_it->is_string())
            mimetype = mime_it->get<std::string>();
        std::string path;
        if (const auto path_it = resp.find("path"); path_it != resp.end() && path_it->is_string())
            path = path_it->get<std::string>();
        bool cont = false;
        if (const auto cont_it = resp.find("continue"); cont_it != resp.end()) {
            if (!cont_it->is_boolean())
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            cont = cont_it->get<bool>();
        }

        std::string key;
        for (const std::string& requested_path : requested) {
            if (path == requested_path ||
                (path.size() > requested_path.size() && path.compare(0, requested_path.size(), requested_path) == 0 &&
                 path[requested_path.size()] == '#')) {
                key = requested_path;
                break;
            }
        }
        if (key.empty()) {
            if (requested.size() == 1)
                key = requested.front();
            else if (!path.empty())
                key = path;
            else if (!requested.empty())
                key = requested.front();
        }

        const char* bytes = reinterpret_cast<const char*>(payload);
        if (cont) {
            slots[key].append(bytes, static_cast<std::size_t>(size));
            return FILE_RESULT_CONTINUE;
        }
        std::string combined;
        auto slot_it = slots.find(key);
        if (slot_it != slots.end() && !slot_it->second.empty()) {
            slot_it->second.append(bytes, static_cast<std::size_t>(size));
            combined = std::move(slot_it->second);
            slot_it->second.clear();
        } else {
            combined.assign(bytes, static_cast<std::size_t>(size));
        }
        {
            PrinterFileMetadata meta;
            const bool parsed = mimetype == "application/json"
                                    ? parse_metadata_json(combined, meta)
                                    : BBLPrinterFileSession::parse_model_archive_metadata(combined, meta);
            if (parsed)
                metadata_by_path[key] = std::move(meta);
        }
        return header_result == FILE_RESULT_CONTINUE ? FILE_RESULT_CONTINUE : 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        if (!batch) {
            PrinterFileMetadata meta;
            if (result == 0 && !requested.empty()) {
                const auto it = metadata_by_path.find(requested.front());
                if (it != metadata_by_path.end())
                    meta = it->second;
            }
            auto cb = std::move(single_callback);
            post([cb = std::move(cb), result, meta]() mutable {
                if (cb)
                    cb(result, meta);
            });
            return;
        }
        PrinterFileMetadataBatch outcome;
        if (result == 0) {
            outcome.request_result = 0;
            outcome.result         = 0;
            for (const std::string& path : requested) {
                PrinterFileMetadataEntry entry;
                entry.path   = path;
                entry.result = 0;
                if (const auto it = metadata_by_path.find(path); it != metadata_by_path.end())
                    entry.meta = it->second;
                outcome.results.push_back(std::move(entry));
            }
        } else {
            outcome.request_result = result;
            outcome.result         = result;
            for (const std::string& path : requested) {
                PrinterFileMetadataEntry entry;
                entry.path   = path;
                entry.result = result;
                outcome.results.push_back(std::move(entry));
            }
        }
        auto cb = std::move(batch_callback);
        post([cb = std::move(cb), outcome = std::move(outcome)]() mutable {
            if (cb)
                cb(outcome);
        });
    }
};

struct ModelArchiveOperation final : FileOperation
{
    PrinterFileModelArchiveFn callback;
    PostFn                    post;
    std::string               bytes;

    int on_frame(int header_result, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!resp.is_object())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::int64_t size = 0;
        if (const auto size_it = resp.find("size"); size_it != resp.end()) {
            if (!json_to_int64(*size_it, size) || size < 0)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
        }
        if (static_cast<std::size_t>(size) > payload_len)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (size > 0)
            bytes.append(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
        bool cont = header_result == FILE_RESULT_CONTINUE;
        if (const auto cont_it = resp.find("continue"); cont_it != resp.end()) {
            if (!cont_it->is_boolean())
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            cont = cont_it->get<bool>();
        }
        return cont ? FILE_RESULT_CONTINUE : 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        auto data = result == 0 ? std::move(bytes) : std::string();
        auto cb   = std::move(callback);
        post([cb = std::move(cb), result, data = std::move(data)]() mutable {
            if (cb)
                cb(result, std::move(data));
        });
    }
};

struct DeleteOperation final : FileOperation
{
    bool                         batch = false;
    std::vector<std::string>     paths;
    PrinterFileDeleteFn          single_callback;
    PrinterFileDeleteBatchFn     batch_callback;
    PostFn                       post;
    PrinterFileDeleteOutcome     outcome;

    void parse_reply(const nlohmann::json& resp)
    {
        if (!resp.is_object())
            return;
        if (const auto reason_it = resp.find("reason"); reason_it != resp.end() && reason_it->is_string())
            outcome.reason = reason_it->get<std::string>();
        if (const auto failed_it = resp.find("failed"); failed_it != resp.end() && failed_it->is_array()) {
            outcome.failed.clear();
            for (const nlohmann::json& item : *failed_it)
                if (item.is_string())
                    outcome.failed.push_back(item.get<std::string>());
        }
    }

    int on_frame(int, const nlohmann::json& resp, const unsigned char*, std::size_t) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        parse_reply(resp);
        outcome.answered = true;
        outcome.result   = 0;
        if (!outcome.failed.empty())
            outcome.result = BAMBU_NETWORK_ERR_INVALID_RESULT;
        return outcome.result;
    }

    void on_error(int mapped_result, const nlohmann::json& resp) override
    {
        parse_reply(resp);
        outcome.answered = true;
        outcome.result   = mapped_result;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        if (!batch) {
            auto cb = std::move(single_callback);
            post([cb = std::move(cb), result]() {
                if (cb)
                    cb(result);
            });
            return;
        }
        PrinterFileDeleteOutcome out = outcome;
        if (result == BAMBU_NETWORK_ERR_CANCELED || (out.result == 0 && result != 0))
            out.result = result;
        if (out.result == 0 && !out.failed.empty())
            out.result = BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (!out.answered) {
            out.result = result != 0 ? result : BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
            out.failed = paths;
        } else if (out.result != 0 && out.failed.empty()) {
            out.failed = paths;
        }
        auto cb = std::move(batch_callback);
        post([cb = std::move(cb), out = std::move(out)]() mutable {
            if (cb)
                cb(out);
        });
    }
};

struct ReadOperation final : FileOperation
{
    PrinterFileChunkFn chunk;
    PrinterFileReadFn  done;
    std::unique_ptr<Md5> md5;

    int on_frame(int, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!resp.is_object())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        const auto offset_it = resp.find("offset");
        const auto total_it  = resp.find("total");
        const auto size_it   = resp.find("size");
        if (offset_it == resp.end() || total_it == resp.end() || size_it == resp.end())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::int64_t offset = 0, total = 0, size = 0;
        if (!json_to_int64(*offset_it, offset) || !json_to_int64(*total_it, total) || !json_to_int64(*size_it, size) ||
            offset < 0 || total < 0 || size < 0 || static_cast<std::size_t>(size) > payload_len)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::string bytes(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
        if (chunk) {
            if (!chunk(static_cast<std::uint64_t>(offset), bytes))
                return BAMBU_NETWORK_ERR_CANCELED;
        }
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!md5)
            md5 = std::make_unique<Md5>();
        if (size > 0)
            md5->add(bytes.data(), bytes.size());
        if (offset + size < total)
            return FILE_RESULT_CONTINUE;
        const auto md5_it = resp.find("file_md5");
        if (md5_it == resp.end() || !md5_it->is_string())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        const std::string expected = md5_it->get<std::string>();
        const std::string actual   = md5 ? md5->hex() : std::string();
        if (!ascii_iequals(actual, expected))
            return BAMBU_NETWORK_ERR_CHECK_MD5_FAILED;
        return 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        auto cb = std::move(done);
        if (cb)
            cb(result);
    }
};

struct ProjectFileOperation final : FileOperation
{
    PrinterProjectFileFn callback;
    PostFn               post;
    std::string          bytes;
    std::unique_ptr<Md5> md5;

    int on_frame(int, const nlohmann::json& resp, const unsigned char* payload, std::size_t payload_len) override
    {
        if (finished.load())
            return FILE_RESULT_CONTINUE;
        if (!resp.is_object())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (const auto param_it = resp.find("mem_dl_param_size"); param_it != resp.end()) {
            std::int64_t n = 0;
            if (!json_to_int64(*param_it, n) || n < 0 || static_cast<std::size_t>(n) > payload_len)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            const nlohmann::json control =
                nlohmann::json::parse(std::string(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(n)), nullptr, false);
            if (control.is_discarded() || !control.is_object())
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            const auto result_it = control.find("result");
            std::int64_t control_result = 0;
            if (result_it == control.end() || !json_to_int64(*result_it, control_result) || control_result == 1)
                return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
            if (const auto size_it = control.find("size"); size_it != control.end()) {
                std::int64_t value = 0;
                if (json_to_int64(*size_it, value) && value == 0)
                    return BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
            }
            return FILE_RESULT_CONTINUE;
        }
        const auto offset_it = resp.find("offset");
        const auto total_it  = resp.find("total");
        const auto size_it   = resp.find("size");
        if (offset_it == resp.end() || total_it == resp.end() || size_it == resp.end())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::int64_t offset = 0, total = 0, size = 0;
        if (!json_to_int64(*offset_it, offset) || !json_to_int64(*total_it, total) || !json_to_int64(*size_it, size) ||
            offset < 0 || total < 0 || size < 0 || static_cast<std::size_t>(size) > payload_len)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (!md5)
            md5 = std::make_unique<Md5>();
        if (size > 0) {
            bytes.append(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
            md5->add(reinterpret_cast<const char*>(payload), static_cast<std::size_t>(size));
        }
        if (offset + size < total)
            return FILE_RESULT_CONTINUE;
        const auto md5_it = resp.find("file_md5");
        if (md5_it == resp.end() || !md5_it->is_string())
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        const std::string expected = md5_it->get<std::string>();
        const std::string actual   = md5 ? md5->hex() : std::string();
        if (!ascii_iequals(actual, expected))
            return BAMBU_NETWORK_ERR_CHECK_MD5_FAILED;
        return 0;
    }

    void finish(int result) override
    {
        if (finished.exchange(true))
            return;
        auto data = result == 0 ? std::move(bytes) : std::string();
        auto cb = std::move(callback);
        post([cb = std::move(cb), result, data = std::move(data)]() mutable {
            if (cb)
                cb(result, std::move(data));
        });
    }
};

std::mutex& file_session_registry_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::vector<std::weak_ptr<BBLPrinterFileSession>>& file_session_registry()
{
    static std::vector<std::weak_ptr<BBLPrinterFileSession>> sessions;
    return sessions;
}

struct DeferredRequest
{
    std::shared_ptr<FileOperation> op;
    int                            command = 0;
    nlohmann::json                 request;
    std::string                    payload;
};

} // namespace

bool BBLPrinterFileSession::decode_file_list(const nlohmann::json& resp, PrinterFileRoot root, std::size_t offset,
                                             std::vector<PrinterFileEntry>& entries, bool& truncated)
{
    entries.clear();
    truncated = false;
    if (!resp.is_object())
        return false;
    const auto files_it = resp.find("file_lists");
    if (files_it == resp.end() || !files_it->is_array())
        return false;
    std::vector<PrinterFileEntry> parsed;
    parsed.reserve(files_it->size());
    for (const nlohmann::json& f : *files_it) {
        if (!f.is_object())
            return false;
        const auto name_it = f.find("name");
        if (name_it == f.end() || !name_it->is_string())
            return false;
        PrinterFileEntry entry;
        entry.name = name_it->get<std::string>();
        if (const auto path_it = f.find("path"); path_it != f.end() && path_it->is_string())
            entry.path = path_it->get<std::string>();
        if (const auto time_it = f.find("time"); time_it != f.end()) {
            std::int64_t value = 0;
            if (json_to_int64(*time_it, value))
                entry.modified = value;
        }
        if (const auto size_it = f.find("size"); size_it != f.end()) {
            std::uint64_t value = 0;
            if (json_to_uint64(*size_it, value))
                entry.size = value;
        }
        if (root != PrinterFileRoot::Timelapse && entry.path.empty())
            return false;
        if (root == PrinterFileRoot::Timelapse && entry.path.empty())
            entry.identifier_kind = PrinterFileIdentifierKind::Name;
        if (const auto dir_it = f.find("is_dir"); dir_it != f.end() && dir_it->is_boolean())
            entry.is_dir = dir_it->get<bool>();
        if (is_listed(root, entry))
            parsed.push_back(std::move(entry));
    }
    std::sort(parsed.begin(), parsed.end(), [](const PrinterFileEntry& a, const PrinterFileEntry& b) {
        if (a.modified != b.modified)
            return a.modified > b.modified;
        if (a.is_dir != b.is_dir)
            return a.is_dir;
        if (a.path != b.path)
            return a.path < b.path;
        return a.name < b.name;
    });
    const auto truncated_it = resp.find("truncated");
    truncated = truncated_it != resp.end() && truncated_it->is_boolean() && truncated_it->get<bool>();
    const std::size_t start = std::min(offset, parsed.size());
    entries.reserve(parsed.size() - start);
    for (std::size_t i = start; i < parsed.size(); ++i)
        entries.push_back(std::move(parsed[i]));
    return true;
}

bool BBLPrinterFileSession::parse_model_archive_metadata(const std::string& bytes, PrinterFileMetadata& meta)
{
    if (bytes.empty())
        return false;
    std::istringstream is(bytes, std::ios::binary);
    DynamicPrintConfig config;
    Model              model;
    PlateDataPtrs      plates;
    Semver             version;
    const ScopeGuard   release_plates([&plates] { release_PlateData_list(plates); });
    const bool         loaded = load_gcode_3mf_from_stream(is, &config, &model, &plates, &version);
    if (loaded) {
        double total_time = 0.0;
        double total_weight = 0.0;
        for (const PlateData* plate : plates) {
            if (!plate)
                continue;
            const bool sliced = plate->is_sliced_valid || !plate->gcode_file.empty() || !plate->gcode_prediction.empty() ||
                                !plate->gcode_weight.empty();
            if (!sliced)
                continue;
            total_time += std::atof(plate->gcode_prediction.c_str());
            total_weight += std::atof(plate->gcode_weight.c_str());
            if (plate->plate_index >= 0)
                meta.plates.push_back(plate->plate_index + 1);
            if (!plate->thumbnail_file.empty() && meta.thumbnail.empty())
                meta.thumbnail = plate->thumbnail_file;
            if (!plate->gcode_file.empty() && !plate->thumbnail_file.empty())
                meta.plate_thumbnails.push_back(plate->thumbnail_file);
        }
        if (model.model_info) {
            meta.title = model.model_info->model_name;
            const auto thumbnail = model.model_info->metadata_items.find("Thumbnail");
            if (thumbnail != model.model_info->metadata_items.end() && !thumbnail->second.empty())
                meta.thumbnail = thumbnail->second;
        }
        if (std::isfinite(total_time) && total_time >= 0.0 && total_time <= std::numeric_limits<int>::max())
            meta.estimated_time = static_cast<int>(std::llround(total_time));
        if (std::isfinite(total_weight))
            meta.filament_weight = total_weight;
        std::sort(meta.plates.begin(), meta.plates.end());
        meta.plates.erase(std::unique(meta.plates.begin(), meta.plates.end()), meta.plates.end());
    }
    return loaded;
}

void register_bbl_printer_file_session(const std::shared_ptr<BBLPrinterFileSession>& session)
{
    if (!session)
        return;
    std::lock_guard<std::mutex> lock(file_session_registry_mutex());
    auto& sessions = file_session_registry();
    sessions.erase(std::remove_if(sessions.begin(), sessions.end(), [](const std::weak_ptr<BBLPrinterFileSession>& item) {
        return item.expired();
    }), sessions.end());
    sessions.push_back(session);
}

void shutdown_all_bbl_printer_file_sessions()
{
    std::vector<std::shared_ptr<BBLPrinterFileSession>> sessions;
    {
        std::lock_guard<std::mutex> lock(file_session_registry_mutex());
        for (const std::weak_ptr<BBLPrinterFileSession>& weak : file_session_registry())
            if (auto session = weak.lock())
                sessions.push_back(std::move(session));
        file_session_registry().clear();
    }
    for (const std::shared_ptr<BBLPrinterFileSession>& session : sessions)
        session->shutdown();
}

struct BBLPrinterFileSession::Impl
{
    explicit Impl(std::shared_ptr<BBLPrinterTransport> transport_in)
        : transport(std::move(transport_in))
    {}
    ~Impl() { shutdown(); }

    PrinterFileConnectionInfo current_info_locked() const
    {
        PrinterFileConnectionInfo info;
        info.waiting_enable  = waiting_enable;
        info.waiting_support = waiting_support;
        info.status          = status;
        return info;
    }

    PostFn post_fn()
    {
        std::function<void(std::function<void()>)> queue;
        {
            std::lock_guard<std::mutex> lock(mutex);
            queue = main_queue;
        }
        if (queue)
            return queue;
        return [](std::function<void()> fn) {
            if (fn)
                fn();
        };
    }

    void ensure_worker_locked()
    {
        if (!worker_started && !shutdown_flag.load()) {
            worker = std::thread([this]() { worker_loop(); });
            worker_started = true;
            worker_id      = worker.get_id();
        }
    }

    void take_pending_locked(std::vector<std::shared_ptr<FileOperation>>& ops)
    {
        for (auto& entry : pending)
            if (entry.second)
                ops.push_back(std::move(entry.second));
        pending.clear();
    }

    void assign_target_locked(const std::string& url, std::vector<std::shared_ptr<FileOperation>>& failed,
                              bool start_worker = true, bool force_new_epoch = false)
    {
        const bool url_changed = target_url != url;
        if (url_changed || url.empty() || force_new_epoch) {
            if (url_changed || !url.empty() || force_new_epoch) {
                take_pending_locked(failed);
                send_queue.clear();
            }
            if (url_changed || force_new_epoch)
                ++target_epoch;
            target_url = url;
        }
        if (url.empty()) {
            connect_requested = false;
            retry_after       = {};
        } else {
            retry_after       = {};
            connect_requested = true;
            if (start_worker)
                ensure_worker_locked();
        }
        cv.notify_all();
    }

    void clear_target_locked(std::vector<std::shared_ptr<FileOperation>>& failed)
    {
        // A reset clears the target even when it is already empty, and every reconnect to the same
        // URL after it starts a new epoch.
        assign_target_locked(std::string(), failed, true, true);
    }

    static bool same_prepare_state(const BblTransportDeviceInfo& a, bool a_enabled, const BblTransportDeviceInfo& b,
                                   bool b_enabled)
    {
        return a_enabled == b_enabled && a.dev_id == b.dev_id && a.model_id == b.model_id && a.dev_ver == b.dev_ver &&
               a.lan_ip == b.lan_ip && a.lan_user == b.lan_user && a.lan_passwd == b.lan_passwd &&
               a.net_ver == b.net_ver && a.cli_id == b.cli_id && a.lan_mode == b.lan_mode &&
               a.device_busy == b.device_busy && a.media.file_local == b.media.file_local &&
               a.media.file_remote == b.media.file_remote;
    }

    int submit(const std::shared_ptr<FileOperation>& op, int command, const nlohmann::json& request, const std::string& payload)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shutdown_flag.load())
                return BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
            if (target_url.empty()) {
                // A transparent preparation is scheduled or resolving: hold the operation until the
                // target exists (or preparation fails and finishes it with an error).
                if (prepare_in_flight || prepare_scheduled) {
                    deferred_requests.push_back(DeferredRequest{op, command, request, payload});
                    return 0;
                }
                return BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
            }
        }
        return enqueue(op, command, request, payload);
    }

    void flush_deferred()
    {
        std::vector<DeferredRequest> requests;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (target_url.empty() || shutdown_flag.load())
                return;
            requests.swap(deferred_requests);
        }
        for (DeferredRequest& request : requests) {
            const int result = enqueue(request.op, request.command, request.request, request.payload);
            if (result != 0 && request.op)
                request.op->finish(result);
        }
    }

    void fail_deferred(int result)
    {
        std::vector<DeferredRequest> requests;
        {
            std::lock_guard<std::mutex> lock(mutex);
            requests.swap(deferred_requests);
        }
        for (DeferredRequest& request : requests)
            if (request.op)
                request.op->finish(result);
    }

    int enqueue(const std::shared_ptr<FileOperation>& op, int command, const nlohmann::json& request, const std::string& payload)
    {
        std::string message;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shutdown_flag.load() || target_url.empty())
                return BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
            const auto now = std::chrono::steady_clock::now();
            if (!connected && now < retry_after)
                return BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
            ensure_worker_locked();
            const std::uint32_t sequence = next_sequence++;
            message = encode_request(command, sequence, request, payload);
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                "tunnel", "request", PrinterCommLogger::body_for_log(message, 65536)));
            pending.emplace(sequence, op);
            send_queue.emplace_back(sequence, std::move(message));
            connect_requested = true;
            cv.notify_all();
        }
        return 0;
    }

    void enqueue_cancel_task(std::uint32_t task_sequence, std::uint64_t epoch)
    {
        std::string message;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shutdown_flag.load() || target_url.empty() || target_epoch != epoch)
                return;
            ensure_worker_locked();
            nlohmann::json request;
            request["tasks"] = nlohmann::json::array({task_sequence});
            const std::uint32_t sequence = next_sequence++;
            message = encode_request(FILE_TASK_CANCEL, sequence, request, {});
            PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
                "tunnel", "request", PrinterCommLogger::body_for_log(message, 65536)));
            send_queue.emplace_back(sequence, std::move(message));
            connect_requested = true;
            cv.notify_all();
        }
    }

    void shutdown()
    {
        std::vector<std::shared_ptr<FileOperation>> failed;
        std::vector<DeferredRequest>                deferred;
        std::thread                                 to_join;
        {
            std::unique_lock<std::mutex> shutdown_lock(shutdown_mutex);
            if (shutdown_flag.exchange(true)) {
                if (shutdown_complete)
                    return;
                // A callback re-entering shutdown from the shutdown thread or from the worker being
                // joined must not wait on work that is waiting for it.
                if (shutdown_owner == std::this_thread::get_id() || worker_id == std::this_thread::get_id())
                    return;
                shutdown_cv.wait(shutdown_lock, [this]() { return shutdown_complete; });
                return;
            }
            shutdown_owner = std::this_thread::get_id();
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++prepare_generation;
                waiting_enable  = false;
                waiting_support = false;
                status.clear();
                done_cb          = nullptr;
                failure_cb       = nullptr;
                retry_cb         = nullptr;
                prepared_once    = false;
                last_enabled     = false;
                tunnel_failed    = false;
                prepare_in_flight = false;
                prepare_scheduled = false;
                pfs_prepared      = false;
                ip_dialog_active  = false;
                ip_dialog_prompted = false;
                ip_dialog_generation = 0;
                target_url.clear();
                ++target_epoch;
                connect_requested = false;
                retry_after       = {};
                take_pending_locked(failed);
                send_queue.clear();
                deferred.swap(deferred_requests);
                if (worker_started && worker.joinable())
                    to_join = std::move(worker);
                worker_started = false;
                cv.notify_all();
            }
        }
        // Join and invoke external callbacks outside the shutdown serialization lock so a callback
        // can re-enter the session without deadlocking and without delaying another shutdown.
        if (to_join.joinable()) {
            if (to_join.get_id() == std::this_thread::get_id())
                to_join.detach();
            else
                to_join.join();
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            connected       = false;
            connected_epoch = 0;
            connected_url.clear();
        }
        for (DeferredRequest& request : deferred)
            if (request.op)
                request.op->finish(BAMBU_NETWORK_ERR_CANCELED);
        for (auto& op : failed)
            if (op)
                op->finish(BAMBU_NETWORK_ERR_CANCELED);
        {
            std::lock_guard<std::mutex> shutdown_lock(shutdown_mutex);
            shutdown_complete = true;
            shutdown_cv.notify_all();
        }
    }

    void reset_connection()
    {
        std::vector<std::shared_ptr<FileOperation>> failed;
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++prepare_generation;
            waiting_enable  = false;
            waiting_support = false;
            status.clear();
            done_cb          = nullptr;
            failure_cb       = nullptr;
            retry_cb         = nullptr;
            prepared_once    = false;
            last_enabled     = false;
            tunnel_failed    = false;
            prepare_in_flight = false;
            prepare_scheduled = false;
            pfs_prepared      = false;
            ip_dialog_active  = false;
            ip_dialog_prompted = false;
            ip_dialog_generation = 0;
            snapshot         = BblTransportDeviceInfo{};
            clear_target_locked(failed);
        }
        fail_deferred(BAMBU_NETWORK_ERR_CANCELED);
        for (auto& op : failed)
            if (op)
                op->finish(BAMBU_NETWORK_ERR_CANCELED);
    }

    bool retry_available()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return !shutdown_flag.load() && prepared_once && (static_cast<bool>(done_cb) || static_cast<bool>(failure_cb));
    }

    bool prepare(const std::weak_ptr<BBLPrinterFileSession>& weak, const BblTransportDeviceInfo& snap, bool enabled,
                 PrinterFileConnectionInfoFn done, PrinterFileConnectionErrorFn on_failure,
                 std::function<void()> retry_requested, bool store, bool force_retry = false,
                 bool allow_ip_dialog = true, bool explicit_retry = false)
    {
        constexpr int BRANCH_DISABLED    = 0;
        constexpr int BRANCH_UNSUPPORTED = 1;
        constexpr int BRANCH_BUSY        = 2;
        constexpr int BRANCH_LOCAL       = 3;
        constexpr int BRANCH_IP_MISSING  = 4;
        constexpr int BRANCH_LAN         = 5;
        constexpr int BRANCH_REMOTE      = 6;

        PrinterFileConnectionInfo           info;
        int                                 branch          = BRANCH_DISABLED;
        std::string                         local_url;
        std::uint64_t                       generation      = 0;
        std::vector<std::shared_ptr<FileOperation>> failed;
        PrinterFileConnectionInfoFn         done_now;
        std::function<void()>               retry_now;
        bool                                report_only     = false;
        bool                                flush_after     = false;
        bool                                fail_after      = false;
        bool                                show_ip_dialog  = false;
        bool                                retry_handled   = false;
        PrinterFileConnectionInfo           report_info;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shutdown_flag.load()) {
                prepare_scheduled = false;
                return false;
            }
            // A rejected explicit retry must not disturb a scheduled transparent preparation.
            if (explicit_retry && (!prepared_once || (!done_cb && !failure_cb)))
                return false;
            const bool same_state = prepared_once && same_prepare_state(snapshot, last_enabled, snap, enabled);
            if (!force_retry && same_state) {
                if (store) {
                    done_cb    = std::move(done);
                    failure_cb = std::move(on_failure);
                    retry_cb   = std::move(retry_requested);
                    pfs_prepared = true;
                }
                done_now = done_cb;
                if (prepare_in_flight)
                    return false;
                report_info = current_info_locked();
                report_only = true;
            } else if (force_retry && (prepare_in_flight || ip_dialog_active)) {
                // A retry must not invalidate an in-flight resolution or reopen an active IP dialog.
                if (store) {
                    done_cb    = std::move(done);
                    failure_cb = std::move(on_failure);
                    retry_cb   = std::move(retry_requested);
                    pfs_prepared = true;
                }
                prepare_scheduled = false;
                return static_cast<bool>(done_cb) || static_cast<bool>(failure_cb);
            } else {
                if (!enabled) {
                    info.waiting_enable  = true;
                    info.waiting_support = waiting_support;
                    info.status          = _u8L("Please confirm if the printer is connected.");
                    branch               = BRANCH_DISABLED;
                } else {
                    info.waiting_enable = false;
                    const BblFileRoute route = bbl_file_route(snap);
                    info.status              = transport ? route.status : std::string();
                    info.waiting_support     = route.state == PrinterEndpointState::Unsupported;
                    switch (route.state) {
                    case PrinterEndpointState::Unsupported:
                        branch = BRANCH_UNSUPPORTED;
                        break;
                    case PrinterEndpointState::Busy:
                        branch = BRANCH_BUSY;
                        break;
                    case PrinterEndpointState::Local:
                        info.status.clear();
                        local_url = transport ? transport->local_file_url(snap) : std::string();
                        branch    = BRANCH_LOCAL;
                        break;
                    case PrinterEndpointState::AddressRequired:
                        branch = BRANCH_IP_MISSING;
                        break;
                    case PrinterEndpointState::LanOnlyUnavailable:
                        branch = BRANCH_LAN;
                        break;
                    case PrinterEndpointState::Remote:
                        branch = BRANCH_REMOTE;
                        break;
                    case PrinterEndpointState::Disabled:
                    default:
                        info.waiting_support = true;
                        branch               = BRANCH_UNSUPPORTED;
                        break;
                    }
                }

                const bool state_changed = prepared_once && !same_state;
                generation                = ++prepare_generation;
                snapshot                  = snap;
                last_enabled              = enabled;
                waiting_enable            = info.waiting_enable;
                waiting_support           = info.waiting_support;
                status                    = info.status;
                prepared_once             = true;
                tunnel_failed             = false;
                prepare_scheduled         = false;
                prepare_in_flight         = branch == BRANCH_REMOTE;
                if (store)
                    pfs_prepared = true;
                if (store) {
                    done_cb    = std::move(done);
                    failure_cb = std::move(on_failure);
                    retry_cb   = std::move(retry_requested);
                } else if (retry_requested) {
                    retry_cb = std::move(retry_requested);
                }
                if (state_changed || force_retry)
                    ip_dialog_prompted = false;
                done_now      = done_cb;
                retry_now     = retry_cb;
                retry_handled = static_cast<bool>(done_cb) || static_cast<bool>(failure_cb);

                if (branch == BRANCH_LOCAL) {
                    assign_target_locked(local_url, failed, true, force_retry);
                    flush_after = true;
                } else {
                    clear_target_locked(failed);
                    if (branch != BRANCH_REMOTE)
                        fail_after = true;
                }
                if (branch == BRANCH_IP_MISSING && allow_ip_dialog && !ip_dialog_active && !ip_dialog_prompted) {
                    ip_dialog_active     = true;
                    ip_dialog_prompted   = true;
                    ip_dialog_generation = generation;
                    show_ip_dialog       = true;
                }
            }
        }

        if (report_only) {
            if (done_now)
                done_now(report_info);
            return retry_handled;
        }
        for (auto& op : failed)
            if (op)
                op->finish(BAMBU_NETWORK_ERR_CANCELED);
        if (flush_after)
            flush_deferred();
        if (fail_after)
            fail_deferred(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
        // A remote camera URL is resolved asynchronously; report the branch once its destination is
        // known (success) or its failure through on_failure, so the filesystem does not start listing
        // before the tunnel target exists.
        if (branch != BRANCH_REMOTE && done_now)
            done_now(info);

        if (show_ip_dialog) {
            auto show = [weak, generation, retry_now]() {
                auto self = weak.lock();
                if (!self)
                    return;
                bool current = false;
                {
                    std::lock_guard<std::mutex> lock(self->m_impl->mutex);
                    if (self->m_impl->ip_dialog_generation == generation) {
                        if (self->m_impl->shutdown_flag.load() || self->m_impl->prepare_generation != generation)
                            self->m_impl->ip_dialog_active = false;
                        else
                            current = true;
                    }
                }
                if (!current)
                    return;
                bool retry = false;
                if (wxTheApp)
                    retry = GUI::wxGetApp().show_modal_ip_address_enter_dialog(false, _L("LAN Connection Failed (Failed to view sdcard)"));
                bool trigger = false;
                {
                    std::lock_guard<std::mutex> lock(self->m_impl->mutex);
                    if (self->m_impl->ip_dialog_generation == generation)
                        self->m_impl->ip_dialog_active = false;
                    if (!self->m_impl->shutdown_flag.load() && self->m_impl->prepare_generation == generation && retry)
                        trigger = true;
                }
                if (trigger && retry_now)
                    retry_now();
            };
            if (wxTheApp && !wxIsMainThread())
                wxTheApp->CallAfter(std::move(show));
            else
                show();
        } else if (branch == BRANCH_REMOTE) {
            start_remote(weak, generation, snap);
        }
        return retry_handled;
    }

    void start_remote(const std::weak_ptr<BBLPrinterFileSession>& weak, std::uint64_t generation,
                      const BblTransportDeviceInfo& device)
    {
        auto resolved = [weak, generation](BblRemoteResolution resolution) mutable {
            auto apply = [weak, generation, resolution = std::move(resolution)]() mutable {
                auto self = weak.lock();
                if (!self)
                    return;
                Impl& impl = *self->m_impl;
                const bool ok = resolution.ok && !resolution.url.empty();
                std::vector<std::shared_ptr<FileOperation>> failed;
                PrinterFileConnectionInfo info;
                PrinterFileConnectionInfoFn done;
                PrinterFileConnectionErrorFn on_failure;
                {
                    std::lock_guard<std::mutex> lock(impl.mutex);
                    if (impl.shutdown_flag.load() || impl.prepare_generation != generation)
                        return;
                    impl.prepare_in_flight = false;
                    if (ok) {
                        impl.assign_target_locked(resolution.url, failed);
                        impl.status.clear();
                    } else {
                        impl.clear_target_locked(failed);
                        impl.status = resolution.message.empty()
                                          ? _u8L("Connection Failed. Please check the network and try again")
                                          : resolution.message;
                    }
                    info       = impl.current_info_locked();
                    done       = impl.done_cb;
                    on_failure = impl.failure_cb;
                }
                for (auto& op : failed)
                    if (op)
                        op->finish(ok ? BAMBU_NETWORK_ERR_CANCELED : BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
                if (ok) {
                    impl.flush_deferred();
                    if (done)
                        done(info);
                } else {
                    impl.fail_deferred(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
                    if (on_failure)
                        on_failure(info.status);
                }
            };
            if (wxTheApp)
                wxTheApp->CallAfter(std::move(apply));
            else
                apply();
        };
        if (!transport) {
            BblRemoteResolution failure;
            failure.message = _u8L("Connection Failed. Please check the network and try again");
            failure.error   = BAMBU_NETWORK_ERR_CONNECT_FAILED;
            resolved(std::move(failure));
            return;
        }
        transport->resolve_remote_endpoint(device, device.media.file_remote, std::move(resolved));
    }

    int connect_tunnel(NativeTunnel& tunnel, const std::string& url)
    {
        int rc = tunnel.open(url);
        if (rc != 0)
            return rc;
        const auto start = std::chrono::steady_clock::now();
        int ret = 2;
        do {
            ret = tunnel.start();
            if (ret == 2) {
                if (shutdown_flag.load())
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            const auto now = std::chrono::steady_clock::now();
            if (now - start > std::chrono::seconds(3)) {
                BOOST_LOG_TRIVIAL(warning) << "StartStream timeout after 5 seconds.";
                break;
            }
        } while (ret == 2 && !shutdown_flag.load());
        if (ret != 0) {
            tunnel.close();
            return ret;
        }
        return 0;
    }

    void handle_sample(const Bambu_Sample& sample)
    {
        if (!sample.buffer || sample.size <= 0)
            return;
        const std::string_view frame(reinterpret_cast<const char*>(sample.buffer),
                                     static_cast<std::size_t>(sample.size));
        const NativeFileFrame parts = split_native_file_frame(frame);
        const std::string     header(parts.header);
        const unsigned char*  payload     = reinterpret_cast<const unsigned char*>(parts.payload.data());
        const std::size_t     payload_len = parts.payload.size();
        PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event(
            "tunnel", "response",
            {{"header", PrinterCommLogger::body_for_log(header, 65536)},
             {"payload_bytes", static_cast<int>(payload_len)}}));

        nlohmann::json root;
        try {
            std::istringstream iss(header);
            iss >> root;
        } catch (...) {
            return;
        }
        if (!root.is_object())
            return;

        bool has_result = false;
        int  result     = 0;
        int  sequence   = 0;
        nlohmann::json resp;
        if (const auto result_it = root.find("result"); result_it != root.end() && !result_it->is_null()) {
            const auto seq_it = root.find("sequence");
            if (!result_it->is_number_integer() || seq_it == root.end() || !seq_it->is_number_integer())
                return;
            std::int64_t result_value = 0, seq_value = 0;
            if (!json_to_int64(*result_it, result_value) || !json_to_int64(*seq_it, seq_value))
                return;
            if (result_value < std::numeric_limits<int>::min() || result_value > std::numeric_limits<int>::max() ||
                seq_value < 0 || seq_value > std::numeric_limits<int>::max())
                return;
            result     = static_cast<int>(result_value);
            sequence   = static_cast<int>(seq_value);
            has_result = true;
            if (const auto reply_it = root.find("reply"); reply_it != root.end())
                resp = *reply_it;
        } else {
            const auto cmd_it = root.find("cmdtype");
            std::int64_t cmd = 0;
            if (cmd_it != root.end() && json_to_int64(*cmd_it, cmd) && cmd > 0)
                return;
            const auto seq_it = root.find("sequence");
            std::int64_t seq_value = 0;
            if (seq_it == root.end() || !json_to_int64(*seq_it, seq_value) || seq_value < 0 ||
                seq_value > std::numeric_limits<int>::max())
                return;
            sequence = static_cast<int>(seq_value);
            result   = 0;
            if (const auto notify_it = root.find("notify"); notify_it != root.end())
                resp = *notify_it;
        }

        const std::uint32_t seq = static_cast<std::uint32_t>(sequence);

        // Check the pending operation out of the map so this worker thread exclusively owns it while
        // decoding the frame and running external callbacks; reset only drains operations still
        // pending and the epoch check after decoding cancels one checked out across a reset.
        std::shared_ptr<FileOperation> op;
        std::uint64_t                  epoch = 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            epoch = target_epoch;
            const auto it = pending.find(seq);
            if (it != pending.end()) {
                op = std::move(it->second);
                pending.erase(it);
            }
        }
        if (!op || op->finished.load())
            return;

        if (has_result && result != 0 && result != FILE_RESULT_CONTINUE) {
            const int mapped_result = map_file_result(result);
            op->on_error(mapped_result, resp);
            int final_result = mapped_result;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (shutdown_flag.load() || target_epoch != epoch)
                    final_result = BAMBU_NETWORK_ERR_CANCELED;
            }
            op->finish(final_result);
            return;
        }

        const int op_result = op->on_frame(has_result ? result : 0, resp, payload, payload_len);
        int       final_result   = op_result;
        bool      enqueue_cancel = false;
        bool      still_owned    = true;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (shutdown_flag.load() || target_epoch != epoch) {
                final_result = BAMBU_NETWORK_ERR_CANCELED;
            } else if (op_result == FILE_RESULT_CONTINUE) {
                if (pending.find(seq) == pending.end()) {
                    pending.emplace(seq, std::move(op));
                    still_owned = false;
                } else {
                    final_result = BAMBU_NETWORK_ERR_CANCELED;
                }
            } else if (has_result && result == FILE_RESULT_CONTINUE && op_result != 0) {
                enqueue_cancel = true;
            }
        }
        if (still_owned)
            op->finish(final_result);
        if (enqueue_cancel)
            enqueue_cancel_task(seq, epoch);
    }

    void worker_loop()
    {
        NativeTunnel tunnel;
        while (!shutdown_flag.load()) {
            enum class Action { Wait, Close, Connect, Send, Read };
            Action      action = Action::Wait;
            std::string url;
            std::uint64_t epoch = 0;
            std::uint32_t seq = 0;
            std::string message;
            {
                std::unique_lock<std::mutex> lock(mutex);
                if (shutdown_flag.load())
                    break;
                const bool has_target = !target_url.empty();
                if (connected && (!has_target || connected_url != target_url || connected_epoch != target_epoch)) {
                    action = Action::Close;
                } else if (!has_target) {
                    cv.wait(lock, [this]() { return shutdown_flag.load() || !target_url.empty(); });
                    continue;
                } else if (!connected) {
                    const auto now = std::chrono::steady_clock::now();
                    if (!connect_requested && send_queue.empty()) {
                        cv.wait(lock, [this]() {
                            return shutdown_flag.load() || connect_requested || !send_queue.empty() || target_url.empty();
                        });
                        continue;
                    }
                    if (now < retry_after) {
                        cv.wait_until(lock, retry_after);
                        continue;
                    }
                    url   = target_url;
                    epoch = target_epoch;
                    action = Action::Connect;
                } else if (!send_queue.empty()) {
                    seq     = send_queue.front().first;
                    message = send_queue.front().second;
                    url     = target_url;
                    epoch   = target_epoch;
                    action  = Action::Send;
                } else {
                    url    = target_url;
                    epoch  = target_epoch;
                    action = Action::Read;
                }
            }

            if (action == Action::Close) {
                tunnel.close();
                std::lock_guard<std::mutex> lock(mutex);
                connected         = false;
                connected_epoch   = 0;
                connected_url.clear();
                cv.notify_all();
                continue;
            }
            if (action == Action::Connect) {
                std::vector<std::shared_ptr<FileOperation>> failed;
                bool stale = false;
                bool error = false;
                PrinterFileConnectionErrorFn failure_now;
                std::string failure_text;
                const int rc = connect_tunnel(tunnel, url);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (shutdown_flag.load() || target_epoch != epoch || target_url != url) {
                        stale = true;
                    } else if (rc == 0) {
                        connected         = true;
                        connected_epoch   = epoch;
                        connected_url     = url;
                        retry_after       = {};
                        connect_requested = !send_queue.empty();
                        cv.notify_all();
                    } else {
                        connected         = false;
                        connected_epoch   = 0;
                        connected_url.clear();
                        connect_requested = false;
                        retry_after       = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        take_pending_locked(failed);
                        send_queue.clear();
                        error = true;
                        status = _u8L("Connection Failed. Please check the network and try again");
                        if (!tunnel_failed) {
                            tunnel_failed = true;
                            failure_now   = failure_cb;
                            failure_text  = status;
                        }
                        cv.notify_all();
                    }
                }
                if (stale) {
                    tunnel.close();
                    continue;
                }
                if (error) {
                    if (failure_now && !failure_text.empty())
                        failure_now(failure_text);
                    for (auto& op : failed)
                        if (op)
                            op->finish(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
                }
                continue;
            }
            if (action == Action::Send) {
                std::vector<std::shared_ptr<FileOperation>> failed;
                bool stale = false;
                bool error = false;
                PrinterFileConnectionErrorFn failure_now;
                std::string failure_text;
                const int rc = tunnel.send(message);
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    stale = shutdown_flag.load() || target_epoch != epoch || target_url != url;
                    if (rc == 0) {
                        if (!send_queue.empty() && send_queue.front().first == seq)
                            send_queue.pop_front();
                    } else if (rc == 2) {
                        if (!stale)
                            cv.wait_for(lock, std::chrono::milliseconds(20));
                    } else if (stale) {
                        // An old target's send failure must not fail the new target's pending work,
                        // enqueue a retry on it, or report its failure callback.
                        connected       = false;
                        connected_epoch = 0;
                        connected_url.clear();
                        cv.notify_all();
                    } else {
                        connected         = false;
                        connected_epoch   = 0;
                        connected_url.clear();
                        connect_requested = false;
                        retry_after       = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        take_pending_locked(failed);
                        send_queue.clear();
                        error = true;
                        status = _u8L("Connection Failed. Please check the network and try again");
                        if (!tunnel_failed) {
                            tunnel_failed = true;
                            failure_now   = failure_cb;
                            failure_text  = status;
                        }
                        cv.notify_all();
                    }
                }
                if (stale && rc != 0 && rc != 2)
                    tunnel.close();
                if (error) {
                    tunnel.close();
                    if (failure_now && !failure_text.empty())
                        failure_now(failure_text);
                    for (auto& op : failed)
                        if (op)
                            op->finish(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
                }
                continue;
            }
            if (action == Action::Read) {
                const int rc = tunnel.read();
                if (rc == 0) {
                    handle_sample(tunnel.last_sample());
                    continue;
                }
                if (rc == 2) {
                    std::unique_lock<std::mutex> lock(mutex);
                    if (shutdown_flag.load() || target_epoch != epoch || target_url != url)
                        continue;
                    const int ms = (send_queue.empty() && pending.empty()) ? 1000 : 20;
                    cv.wait_for(lock, std::chrono::milliseconds(ms));
                    continue;
                }
                tunnel.close();
                std::vector<std::shared_ptr<FileOperation>> failed;
                PrinterFileConnectionErrorFn failure_now;
                std::string failure_text;
                bool stale = false;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    stale = shutdown_flag.load() || target_epoch != epoch || target_url != url;
                    connected       = false;
                    connected_epoch = 0;
                    connected_url.clear();
                    if (stale) {
                        // A read failure from an old target must not drain or report on the new one.
                        cv.notify_all();
                    } else {
                        connect_requested = false;
                        retry_after       = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                        take_pending_locked(failed);
                        send_queue.clear();
                        status = _u8L("Connection Failed. Please check the network and try again");
                        if (!tunnel_failed) {
                            tunnel_failed = true;
                            failure_now   = failure_cb;
                            failure_text  = status;
                        }
                        cv.notify_all();
                    }
                }
                if (!stale) {
                    if (failure_now && !failure_text.empty())
                        failure_now(failure_text);
                    for (auto& op : failed)
                        if (op)
                            op->finish(BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
                }
                continue;
            }
        }
        tunnel.close();
    }

    std::shared_ptr<BBLPrinterTransport> transport;

    mutable std::mutex      mutex;
    std::mutex              shutdown_mutex;
    std::condition_variable shutdown_cv;
    std::condition_variable cv;
    bool                    shutdown_complete = false;
    std::thread::id         shutdown_owner{};
    std::thread::id         worker_id{};

    BblTransportDeviceInfo snapshot;
    bool                       waiting_enable  = false;
    bool                       waiting_support = false;
    std::string                status;
    bool                       last_enabled = false;
    bool                       prepared_once = false;
    bool                       tunnel_failed = false;
    bool                       prepare_in_flight = false;
    bool                       prepare_scheduled = false;
    bool                       pfs_prepared = false;
    bool                       ip_dialog_active = false;
    bool                       ip_dialog_prompted = false;
    std::uint64_t              ip_dialog_generation = 0;
    std::uint64_t              prepare_generation = 0;
    PrinterFileConnectionInfoFn  done_cb;
    PrinterFileConnectionErrorFn failure_cb;
    std::function<void()>        retry_cb;
    std::vector<DeferredRequest> deferred_requests;

    std::atomic<bool> shutdown_flag{false};

    std::thread                worker;
    bool                       worker_started = false;
    std::string                target_url;
    std::uint64_t              target_epoch     = 0;
    bool                       connect_requested = false;
    bool                       connected       = false;
    std::uint64_t              connected_epoch = 0;
    std::string                connected_url;
    std::chrono::steady_clock::time_point retry_after{};
    std::uint32_t              next_sequence = 1;
    std::deque<std::pair<std::uint32_t, std::string>> send_queue;
    std::map<std::uint32_t, std::shared_ptr<FileOperation>> pending;
    std::function<void(std::function<void()>)> main_queue;
};

void BBLPrinterFileSessionTestAccess::install_pending_read(BBLPrinterFileSession& session, std::uint32_t sequence,
                                                           PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    if (!session.m_impl)
        return;
    auto op    = std::make_shared<ReadOperation>();
    op->chunk  = std::move(chunk);
    op->done   = std::move(done);
    std::lock_guard<std::mutex> lock(session.m_impl->mutex);
    if (session.m_impl->next_sequence <= sequence)
        session.m_impl->next_sequence =
            sequence == std::numeric_limits<std::uint32_t>::max() ? sequence : sequence + 1;
    session.m_impl->pending[sequence] = std::move(op);
}

void BBLPrinterFileSessionTestAccess::set_target(BBLPrinterFileSession& session, const std::string& url)
{
    if (!session.m_impl)
        return;
    std::vector<std::shared_ptr<FileOperation>> failed;
    {
        std::lock_guard<std::mutex> lock(session.m_impl->mutex);
        session.m_impl->assign_target_locked(url, failed, false, true);
    }
    for (auto& op : failed)
        if (op)
            op->finish(BAMBU_NETWORK_ERR_CANCELED);
}

void BBLPrinterFileSessionTestAccess::inject_sample(BBLPrinterFileSession& session, const std::string& sample)
{
    if (!session.m_impl || sample.empty())
        return;
    const std::int64_t sample_size = static_cast<std::int64_t>(sample.size());
    const int          size        = static_cast<int>(
        std::min<std::int64_t>(sample_size, static_cast<std::int64_t>(std::numeric_limits<int>::max())));
    if (size <= 0)
        return;
    Bambu_Sample raw{};
    raw.buffer = reinterpret_cast<const unsigned char*>(sample.data());
    raw.size   = size;
    session.m_impl->handle_sample(raw);
}

BBLPrinterFileSessionTestAccess::FrameParts BBLPrinterFileSessionTestAccess::split_frame(const std::string& sample)
{
    const NativeFileFrame parts = split_native_file_frame(std::string_view(sample));
    return {std::string(parts.header), std::string(parts.payload)};
}

std::uint64_t BBLPrinterFileSessionTestAccess::target_epoch(const BBLPrinterFileSession& session)
{
    if (!session.m_impl)
        return 0;
    std::lock_guard<std::mutex> lock(session.m_impl->mutex);
    return session.m_impl->target_epoch;
}

bool BBLPrinterFileSessionTestAccess::has_pending(const BBLPrinterFileSession& session, std::uint32_t sequence)
{
    if (!session.m_impl)
        return false;
    std::lock_guard<std::mutex> lock(session.m_impl->mutex);
    return session.m_impl->pending.find(sequence) != session.m_impl->pending.end();
}

std::size_t BBLPrinterFileSessionTestAccess::pending_count(const BBLPrinterFileSession& session)
{
    if (!session.m_impl)
        return 0;
    std::lock_guard<std::mutex> lock(session.m_impl->mutex);
    return session.m_impl->pending.size();
}

std::size_t BBLPrinterFileSessionTestAccess::send_queue_size(const BBLPrinterFileSession& session)
{
    if (!session.m_impl)
        return 0;
    std::lock_guard<std::mutex> lock(session.m_impl->mutex);
    return session.m_impl->send_queue.size();
}

BBLPrinterFileSession::BBLPrinterFileSession(std::string dev_id, std::shared_ptr<BBLPrinterTransport> transport)
    : m_impl(std::make_unique<Impl>(std::move(transport)))
{
    (void) dev_id;
}

BBLPrinterFileSession::~BBLPrinterFileSession()
{
    if (m_impl)
        m_impl->shutdown();
}

void BBLPrinterFileSession::shutdown()
{
    if (m_impl)
        m_impl->shutdown();
}

bool BBLPrinterFileSession::is_shutdown() const
{
    return !m_impl || m_impl->shutdown_flag.load();
}

void BBLPrinterFileSession::set_main_queue(std::function<void(std::function<void()>)> queue)
{
    if (!m_impl)
        return;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->main_queue = std::move(queue);
}

PrinterFileConnectionInfo BBLPrinterFileSession::connection_info() const
{
    if (!m_impl)
        return {};
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->current_info_locked();
}

bool BBLPrinterFileSession::last_enabled() const
{
    if (!m_impl)
        return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->last_enabled;
}

void BBLPrinterFileSession::prepare_connection(const BblTransportDeviceInfo& snapshot, bool enabled,
                                               PrinterFileConnectionInfoFn done,
                                               PrinterFileConnectionErrorFn on_failure,
                                               std::function<void()> retry_requested)
{
    if (m_impl)
        m_impl->prepare(weak_from_this(), snapshot, enabled, std::move(done), std::move(on_failure),
                        std::move(retry_requested), true, false, true);
}

PrinterFileRetry BBLPrinterFileSession::prepare_retry(const BblTransportDeviceInfo& snapshot, bool enabled)
{
    if (!m_impl)
        return PrinterFileRetry::NotHandled;
    const bool handled =
        m_impl->prepare(weak_from_this(), snapshot, enabled, nullptr, nullptr, nullptr, false, true, true, true);
    return handled ? PrinterFileRetry::Handled : PrinterFileRetry::NotHandled;
}

bool BBLPrinterFileSession::can_retry() const
{
    if (!m_impl)
        return false;
    return m_impl->retry_available();
}

bool BBLPrinterFileSession::begin_transparent_preparation()
{
    if (!m_impl)
        return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->shutdown_flag.load())
        return false;
    if (m_impl->pfs_prepared || m_impl->prepare_in_flight || m_impl->prepare_scheduled)
        return false;
    if (m_impl->prepared_once && !m_impl->target_url.empty() && !m_impl->tunnel_failed)
        return false;
    m_impl->prepare_scheduled = true;
    return true;
}

bool BBLPrinterFileSession::take_scheduled_preparation()
{
    if (!m_impl)
        return false;
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->prepare_scheduled;
}

void BBLPrinterFileSession::prepare_transparent(const BblTransportDeviceInfo& snapshot, bool enabled,
                                                std::function<void()> retry_requested)
{
    if (m_impl)
        m_impl->prepare(weak_from_this(), snapshot, enabled, nullptr, nullptr, std::move(retry_requested), false,
                        true, false);
}

void BBLPrinterFileSession::reset_connection()
{
    if (m_impl)
        m_impl->reset_connection();
}

int BBLPrinterFileSession::list_printer_files(PrinterFileRoot root, const std::string& storage,
                                              const std::string& path, std::size_t offset,
                                              PrinterFileListFn callback)
{
    nlohmann::json request;
    request["type"]        = root == PrinterFileRoot::Timelapse ? "timelapse" : "model";
    if (!storage.empty())
        request["storage"] = storage;
    request["api_version"] = 2;
    request["notify"]      = "DETAIL";
    if (root == PrinterFileRoot::GCodes && !path.empty())
        request["path"] = path;
    auto op      = std::make_shared<ListOperation>();
    op->root     = root;
    op->offset   = offset;
    op->callback = std::move(callback);
    op->post     = m_impl->post_fn();
    return m_impl->submit(op, FILE_LIST_INFO, request, {});
}

int BBLPrinterFileSession::get_printer_file_thumbnail(PrinterFileRoot, const PrinterFileIdentifier& file,
                                                      const std::string& thumbnail,
                                                      PrinterFileThumbnailFn callback)
{
    nlohmann::json request;
    nlohmann::json array = nlohmann::json::array();
    if (file.kind == PrinterFileIdentifierKind::Name) {
        // Old timelapse firmware lists a bare name and expects the legacy `files` request.
        array.push_back(file.value);
        request["files"] = std::move(array);
    } else {
        array.push_back(file.value + "#" + (thumbnail.empty() ? std::string("thumbnail") : thumbnail));
        request["paths"] = std::move(array);
    }
    auto op      = std::make_shared<ThumbnailOperation>();
    op->callback = std::move(callback);
    op->post     = m_impl->post_fn();
    return m_impl->submit(op, FILE_SUB_FILE, request, {});
}

int BBLPrinterFileSession::read_printer_file(PrinterFileRoot, const PrinterFileIdentifier& file, std::uint64_t,
                                            PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    nlohmann::json request;
    if (file.kind == PrinterFileIdentifierKind::Name)
        request["file"] = file.value;
    else
        request["path"] = file.value;
    auto op    = std::make_shared<ReadOperation>();
    op->chunk  = std::move(chunk);
    op->done   = std::move(done);
    return m_impl->submit(op, FILE_DOWNLOAD, request, {});
}

int BBLPrinterFileSession::delete_printer_file(PrinterFileRoot, const PrinterFileIdentifier& file,
                                               PrinterFileDeleteFn callback)
{
    nlohmann::json request;
    nlohmann::json array = nlohmann::json::array();
    array.push_back(file.value);
    if (file.kind == PrinterFileIdentifierKind::Name)
        request["delete"] = std::move(array);
    else
        request["paths"] = std::move(array);
    auto op          = std::make_shared<DeleteOperation>();
    op->batch        = false;
    op->paths.push_back(file.value);
    op->single_callback = std::move(callback);
    op->post         = m_impl->post_fn();
    return m_impl->submit(op, FILE_DEL, request, {});
}

int BBLPrinterFileSession::delete_printer_files(PrinterFileRoot, const std::vector<PrinterFileIdentifier>& files,
                                                PrinterFileDeleteBatchFn callback)
{
    nlohmann::json request;
    nlohmann::json array = nlohmann::json::array();
    const bool has_paths = std::any_of(files.begin(), files.end(), [](const PrinterFileIdentifier& file) {
        return file.kind == PrinterFileIdentifierKind::Path;
    });
    std::vector<std::string> sent;
    for (const PrinterFileIdentifier& file : files) {
        if (has_paths && file.kind != PrinterFileIdentifierKind::Path)
            continue;
        array.push_back(file.value);
        sent.push_back(file.value);
    }
    if (has_paths)
        request["paths"] = std::move(array);
    else
        request["delete"] = std::move(array);
    auto op           = std::make_shared<DeleteOperation>();
    op->batch         = true;
    op->paths         = std::move(sent);
    op->batch_callback = std::move(callback);
    op->post          = m_impl->post_fn();
    return m_impl->submit(op, FILE_DEL, request, {});
}

int BBLPrinterFileSession::get_printer_file_metadata(const std::string& path, PrinterFileMetadataFn callback)
{
    nlohmann::json request;
    nlohmann::json paths = nlohmann::json::array();
    for (const char* suffix : {"#_rels/.rels", "#3D/3dmodel.model", "#Metadata/model_settings.config",
                               "#Metadata/slice_info.config", "#Metadata/project_settings.config"})
        paths.push_back(path + suffix);
    request["paths"] = std::move(paths);
    request["zip"]   = true;
    auto op          = std::make_shared<MetadataOperation>();
    op->requested.push_back(path);
    op->batch             = false;
    op->single_callback   = std::move(callback);
    op->post              = m_impl->post_fn();
    return m_impl->submit(op, FILE_SUB_FILE, request, {});
}

int BBLPrinterFileSession::get_printer_file_metadata_batch(PrinterFileRoot, const std::vector<std::string>& path_list,
                                                           PrinterFileMetadataBatchFn callback)
{
    nlohmann::json request;
    nlohmann::json paths = nlohmann::json::array();
    for (const std::string& path : path_list)
        for (const char* suffix : {"#_rels/.rels", "#3D/3dmodel.model", "#Metadata/model_settings.config",
                                   "#Metadata/slice_info.config", "#Metadata/project_settings.config"})
            paths.push_back(path + suffix);
    request["paths"] = std::move(paths);
    request["zip"]   = true;
    auto op            = std::make_shared<MetadataOperation>();
    op->requested      = path_list;
    op->batch          = true;
    op->batch_callback = std::move(callback);
    op->post           = m_impl->post_fn();
    return m_impl->submit(op, FILE_SUB_FILE, request, {});
}

int BBLPrinterFileSession::fetch_printer_model_archive(const std::string& path,
                                                       const std::vector<std::string>& plate_thumbnails,
                                                       PrinterFileModelArchiveFn callback)
{
    nlohmann::json request;
    nlohmann::json paths = nlohmann::json::array();
    for (const char* suffix : {"#_rels/.rels", "#3D/3dmodel.model", "#Metadata/model_settings.config",
                               "#Metadata/slice_info.config", "#Metadata/project_settings.config"})
        paths.push_back(path + suffix);
    for (const std::string& thumbnail : plate_thumbnails) {
        if (thumbnail.empty())
            continue;
        if (thumbnail.rfind(path + "#", 0) == 0)
            paths.push_back(thumbnail);
        else
            paths.push_back(path + "#" + thumbnail);
    }
    request["paths"] = std::move(paths);
    request["zip"]   = true;
    auto op       = std::make_shared<ModelArchiveOperation>();
    op->callback  = std::move(callback);
    op->post      = m_impl->post_fn();
    return m_impl->submit(op, FILE_SUB_FILE, request, {});
}

int BBLPrinterFileSession::read_project_file(const std::string& rel_path, PrinterProjectFileFn callback)
{
    nlohmann::json param;
    param["sequence_id"]   = 1;
    param["version"]       = 1;
    param["peer_host"]     = "studio";
    param["command"]       = "get_project_file";
    param["file_rel_path"] = rel_path;
    const std::string payload = param.dump();

    nlohmann::json request;
    request["path"]              = "mem:/16";
    request["offset"]            = 0;
    request["mem_dl_param_size"] = payload.size();
    auto op      = std::make_shared<ProjectFileOperation>();
    op->callback = std::move(callback);
    op->post     = m_impl->post_fn();
    return m_impl->submit(op, FILE_DOWNLOAD, request, payload);
}

} // namespace Slic3r
