#pragma once

#include "slic3r/Utils/IPrinterFileOperations.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace Slic3r { namespace GUI { namespace files {

using RequestId = std::uint32_t;
using Strings   = std::vector<std::string>;
using TaskIds   = std::vector<RequestId>;

enum class FileType { Timelapse, Video, Model };

struct FileRef { std::string name; std::string path; };
struct List { FileType type; std::string storage; std::string directory; };
struct Picture { FileRef file; std::string key; };
struct Pictures { std::vector<Picture> items; };
struct Metadata { Strings paths; };
struct FetchModel { std::string path; Strings plate_thumbnails; };
struct Download { FileRef file; };
struct Remove { bool by_path; Strings files; };
struct BeginUpload { std::string storage; std::string path; std::uint32_t total; };
struct UploadChunk { std::uint32_t fragment; std::int64_t offset; std::string bytes; std::optional<std::string> checksum; };
struct MediaAbility { int api_version; };
struct Cancel { TaskIds tasks; };

using Request = std::variant<List, Pictures, Metadata, FetchModel, Download, Remove, BeginUpload, UploadChunk, MediaAbility, Cancel>;

struct Listing { std::vector<PrinterFileEntry> files; bool truncated = false; };
struct CardMetadata { long estimated_time = 0; double filament_weight = 0; };
struct Preview {
    enum class Kind { Missing, Partial, Image, ModelArchive, Metadata };
    Kind                          kind;
    std::string                   name;
    std::string                   path;
    std::string                   mime;
    std::string_view              bytes;
    std::optional<CardMetadata>   metadata;
};
struct ModelData { std::string_view bytes; std::optional<CardMetadata> metadata; };
struct DownloadChunk { std::int64_t offset; std::int64_t total; std::string_view bytes; std::optional<std::string> checksum; bool checksum_error = false; };
struct UploadReady { std::uint32_t chunk_kib; std::int64_t offset; };
struct StorageList { Strings storage; };
struct Cancelled { TaskIds tasks; };
using Body = std::variant<std::monostate, Listing, Preview, ModelData, DownloadChunk, UploadReady, StorageList, Cancelled>;
struct Header { RequestId sequence; int result; };
using Unpack = std::function<Body()>;
struct Outgoing { std::function<void()> trace; std::function<int()> send; };
struct Prepared { Outgoing outgoing; Unpack unpack; };
using ResolveFiles = std::function<std::shared_ptr<IPrinterFileOperations>()>;

// Operation result codes of the file protocol.
enum Result : int {
    SUCCESS                  = 0,
    CONTINUE                 = 1,
    ERROR_JSON               = 2,
    ERROR_PIPE               = 3,
    ERROR_CANCEL             = 4,
    ERROR_RES_BUSY           = 5,
    ERROR_TIME_OUT           = 6,
    FILE_NO_EXIST            = 10,
    FILE_NAME_INVALID        = 11,
    FILE_SIZE_ERR            = 12,
    FILE_OPEN_ERR            = 13,
    FILE_READ_WRITE_ERR      = 14,
    FILE_CHECK_ERR           = 15,
    FILE_TYPE_ERR            = 16,
    STORAGE_UNAVAILABLE      = 17,
    API_VERSION_UNSUPPORT    = 18,
    FILE_EXIST               = 19,
    STORAGE_SPACE_NOT_ENOUGH = 20,
    FILE_CREATE_ERR          = 21,
    FILE_WRITE_ERR           = 22,
    MD5_COMPARE_ERR          = 23,
    FILE_RENAME_ERR          = 24,
    SEND_ERR                 = 25,
    PRINTER_UPDATE_REQUIRED  = 26
};

}}} // namespace Slic3r::GUI::files

namespace Slic3r { namespace GUI {

class IPrinterFileBackend
{
public:
    virtual ~IPrinterFileBackend() = default;

    static constexpr int stream_end  = 1;
    static constexpr int would_block = 2;

    // target is a native tunnel URL for BambuFileBackend, or a device id for AgentFileBackend.
    virtual int open(const std::string& target) = 0;
    // One attempt; the retry policy stays in the receive thread.
    virtual int start() = 0;
    virtual void close() noexcept = 0;
    virtual files::Prepared prepare(files::RequestId id, files::Request request) const = 0;
    // Raw message queued by SetUrl if it reaches the outgoing queue while connected.
    virtual files::Outgoing raw_outgoing(std::string message) const = 0;
    virtual int read() = 0;
    virtual bool decode_header(files::Header& header) = 0;
};

std::unique_ptr<IPrinterFileBackend> make_printer_file_backend();
std::unique_ptr<IPrinterFileBackend> make_agent_file_backend(files::ResolveFiles resolve);

}} // namespace Slic3r::GUI
