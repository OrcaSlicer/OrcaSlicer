#include "PrinterFileSystem.h"
#include "IPrinterFileOperations.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/Utils/PrinterAgentErrors.hpp"

#include "../BitmapCache.hpp"
#include "slic3r/GUI/Jobs/BoostThreadWorker.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <atomic>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/endian/conversion.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/regex.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/weak_ptr.hpp>
#include <boost/uuid/detail/md5.hpp>

#include <cassert>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <functional>
#include <ios>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <slic3r/GUI/Printer/PrinterStorageTypes.hpp>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include <wx/datetime.h>
#include <wx/event.h>
#include <wx/image.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/string.h>
#include <wx/thread.h>
#include <wx/timer.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using Slic3r::IPrinterFileOperations;
using Slic3r::PrinterFileCapabilities;
using Slic3r::PrinterFileCancelledFn;
using Slic3r::PrinterFileChange;
using Slic3r::PrinterFileChangeFn;
using Slic3r::PrinterFileDeleteOutcome;
using Slic3r::PrinterFileEntry;
using Slic3r::PrinterFileError;
using Slic3r::PrinterFileIdentifier;
using Slic3r::PrinterFileIdentifierKind;
using Slic3r::PrinterFileMetadata;
using Slic3r::PrinterFileMetadataBatch;
using Slic3r::PrinterFileMetadataEntry;
using Slic3r::PrinterFileRetry;
using Slic3r::PrinterFileRoot;
using Slic3r::PrinterModelArchiveRequest;
using Slic3r::PrinterStorageActions;
using Slic3r::StoredPrintMode;
using Slic3r::GUI::PrinterStorageCapabilities;

namespace {

std::string last_system_error()
{
    return Slic3r::decode_path(std::error_code(
#ifdef _WIN32
        GetLastError(),
#else
        errno,
#endif
        std::system_category()).message().c_str());
}

std::string safe_download_filename(std::string const &name)
{
    std::string out;
    out.reserve(std::min<std::size_t>(name.size(), 180));
    bool unsafe = name.empty() || name == "." || name == ".." ||
                  (name.size() >= 2 && name[0] == '.' && name[1] == '.');
    for (unsigned char c : name) {
        if (out.size() >= 180) {
            unsafe = true;
            break;
        }
        const bool bad = c == '/' || c == '\\' || c == ':' || c == 0 || c < 32 || c == 127 ||
                         c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*';
        if (bad) {
            out.push_back('_');
            unsafe = true;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty() || std::all_of(out.begin(), out.end(), [](char c) { return c == '.'; }) ||
        out == "." || out == "..") {
        out = "download";
        unsafe = true;
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
        out.back() = '_';
        unsafe = true;
    }
    if (unsafe) {
        std::uint32_t hash = 2166136261u;
        for (unsigned char c : name) {
            hash ^= c;
            hash *= 16777619u;
        }
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "%08x", hash);
        out = std::string("download_") + suffix;
    }
    return out;
}

struct TempFileHandle
{
#ifdef _WIN32
    HANDLE value = INVALID_HANDLE_VALUE;
    bool   identity_valid = false;
    DWORD  volume_serial = 0;
    DWORD  file_index_high = 0;
    DWORD  file_index_low = 0;
    bool valid() const { return value != INVALID_HANDLE_VALUE; }
#else
    int         value = -1;
    int         dir_fd = -1;
    std::string entry_name;
    bool        identity_valid = false;
    dev_t       device = 0;
    ino_t       inode = 0;
    dev_t       dir_device = 0;
    ino_t       dir_inode = 0;
    bool valid() const { return value >= 0; }
#endif
    TempFileHandle() = default;
    TempFileHandle(const TempFileHandle&) = delete;
    TempFileHandle& operator=(const TempFileHandle&) = delete;
    TempFileHandle(TempFileHandle&& other) noexcept { *this = std::move(other); }
    TempFileHandle& operator=(TempFileHandle&& other) noexcept
    {
        if (this != &other) {
            close_quietly();
#ifdef _WIN32
            value              = other.value;
            identity_valid     = other.identity_valid;
            volume_serial      = other.volume_serial;
            file_index_high    = other.file_index_high;
            file_index_low     = other.file_index_low;
            other.value        = INVALID_HANDLE_VALUE;
            other.identity_valid = false;
#else
            value          = other.value;
            dir_fd         = other.dir_fd;
            entry_name     = std::move(other.entry_name);
            identity_valid = other.identity_valid;
            device         = other.device;
            inode          = other.inode;
            dir_device     = other.dir_device;
            dir_inode      = other.dir_inode;
            other.value    = -1;
            other.dir_fd   = -1;
            other.identity_valid = false;
#endif
        }
        return *this;
    }
    ~TempFileHandle() { close_quietly(); }
    void close_value_quietly()
    {
#ifdef _WIN32
        if (value != INVALID_HANDLE_VALUE) {
            ::CloseHandle(value);
            value = INVALID_HANDLE_VALUE;
        }
#else
        if (value >= 0) {
            ::close(value);
            value = -1;
        }
#endif
    }
    void close_dir_quietly()
    {
#ifndef _WIN32
        if (dir_fd >= 0) {
            ::close(dir_fd);
            dir_fd = -1;
        }
#endif
    }
    void close_quietly()
    {
        close_value_quietly();
        close_dir_quietly();
    }
};

bool create_exclusive_temp_file(std::string const &path, TempFileHandle &handle, std::string &error)
{
#ifdef _WIN32
    const std::wstring wide = wxString::FromUTF8(path).ToStdWstring();
    HANDLE opened = ::CreateFileW(wide.c_str(), GENERIC_WRITE | DELETE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (opened == INVALID_HANDLE_VALUE) {
        error = "CreateFileW failed with error " + std::to_string(static_cast<unsigned long>(::GetLastError()));
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!::GetFileInformationByHandle(opened, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        const DWORD last = ::GetLastError();
        FILE_DISPOSITION_INFO disposition{};
        disposition.DeleteFile = TRUE;
        ::SetFileInformationByHandle(opened, FileDispositionInfo, &disposition, sizeof(disposition));
        ::CloseHandle(opened);
        error = "GetFileInformationByHandle failed with error " + std::to_string(static_cast<unsigned long>(last));
        return false;
    }
    handle.value           = opened;
    handle.identity_valid  = true;
    handle.volume_serial   = info.dwVolumeSerialNumber;
    handle.file_index_high = info.nFileIndexHigh;
    handle.file_index_low  = info.nFileIndexLow;
    return true;
#else
    const boost::filesystem::path target(path);
    const boost::filesystem::path parent = target.parent_path().empty() ? boost::filesystem::path(".") : target.parent_path();
    const std::string             name   = target.filename().string();
    int dir_flags = O_RDONLY | O_DIRECTORY;
#ifdef O_CLOEXEC
    dir_flags |= O_CLOEXEC;
#endif
    const int dir_fd = ::open(parent.string().c_str(), dir_flags);
    if (dir_fd < 0) {
        error = last_system_error();
        return false;
    }
    int file_flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
    file_flags |= O_CLOEXEC;
#endif
    const int fd = ::openat(dir_fd, name.c_str(), file_flags, 0666);
    if (fd < 0) {
        error = last_system_error();
        ::close(dir_fd);
        return false;
    }
    struct stat file_stat{};
    struct stat dir_stat{};
    const bool file_stat_ok = ::fstat(fd, &file_stat) == 0;
    const bool dir_stat_ok  = file_stat_ok && ::fstat(dir_fd, &dir_stat) == 0;
    if (!file_stat_ok || !dir_stat_ok || !S_ISREG(file_stat.st_mode)) {
        error = file_stat_ok && dir_stat_ok ? "Temporary file is not a regular file." : last_system_error();
        if (file_stat_ok) {
            struct stat entry_stat{};
            if (::fstatat(dir_fd, name.c_str(), &entry_stat, AT_SYMLINK_NOFOLLOW) == 0 &&
                entry_stat.st_dev == file_stat.st_dev && entry_stat.st_ino == file_stat.st_ino)
                ::unlinkat(dir_fd, name.c_str(), 0);
        }
        ::close(fd);
        ::close(dir_fd);
        return false;
    }
    handle.value          = fd;
    handle.dir_fd         = dir_fd;
    handle.entry_name     = name;
    handle.identity_valid = true;
    handle.device         = file_stat.st_dev;
    handle.inode          = file_stat.st_ino;
    handle.dir_device     = dir_stat.st_dev;
    handle.dir_inode      = dir_stat.st_ino;
    return true;
#endif
}

bool create_unique_temp_file(std::string const &local_path, std::string &out_path, TempFileHandle &out_handle,
                             std::string &error)
{
    static std::atomic<unsigned> counter{0};
    const boost::filesystem::path target(local_path);
    const boost::filesystem::path dir  = target.parent_path();
    const std::string             base = target.filename().string();
    for (int attempt = 0; attempt < 64; ++attempt) {
        const unsigned id = counter.fetch_add(1, std::memory_order_relaxed);
        const long long ticks = static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count());
        const std::string candidate = (dir / (base + "." + std::to_string(Slic3r::get_current_pid()) + "." +
                                              std::to_string(ticks) + "." + std::to_string(id) + ".part")).string();
        std::string create_error;
        TempFileHandle handle;
        if (create_exclusive_temp_file(candidate, handle, create_error)) {
            out_path   = candidate;
            out_handle = std::move(handle);
            return true;
        }
        boost::system::error_code ec;
        if (boost::filesystem::exists(candidate, ec) && !ec)
            continue;
        error = create_error;
        return false;
    }
    error = "Could not create a unique temporary file.";
    return false;
}

bool write_temp_file(TempFileHandle &handle, const char *data, std::size_t size, std::string &error)
{
    if (!handle.valid()) {
        error = "Temporary file handle is not open.";
        return false;
    }
#ifdef _WIN32
    while (size > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 20));
        DWORD written = 0;
        if (!::WriteFile(handle.value, data, chunk, &written, nullptr) || written == 0) {
            error = "WriteFile failed with error " + std::to_string(static_cast<unsigned long>(::GetLastError()));
            return false;
        }
        data += written;
        size -= written;
    }
    return true;
#else
    while (size > 0) {
        const ssize_t written = ::write(handle.value, data, size);
        if (written < 0) {
            if (errno == EINTR)
                continue;
            error = last_system_error();
            return false;
        }
        if (written == 0) {
            error = "Failed to write the temporary file.";
            return false;
        }
        data += written;
        size -= static_cast<std::size_t>(written);
    }
    return true;
#endif
}

bool sync_temp_file(TempFileHandle &handle, std::string &error)
{
    if (!handle.valid()) {
        error = "Temporary file handle is not open.";
        return false;
    }
#ifdef _WIN32
    if (!::FlushFileBuffers(handle.value)) {
        error = "FlushFileBuffers failed with error " + std::to_string(static_cast<unsigned long>(::GetLastError()));
        return false;
    }
#else
    if (::fsync(handle.value) != 0) {
        error = last_system_error();
        return false;
    }
#endif
    return true;
}

bool close_temp_file(TempFileHandle &handle, std::string &error)
{
    if (!handle.valid())
        return true;
#ifdef _WIN32
    if (!::CloseHandle(handle.value)) {
        error = "CloseHandle failed with error " + std::to_string(static_cast<unsigned long>(::GetLastError()));
        handle.value = INVALID_HANDLE_VALUE;
        return false;
    }
    handle.value = INVALID_HANDLE_VALUE;
#else
    const int fd = handle.value;
    handle.value = -1;
    if (::close(fd) != 0) {
        error = last_system_error();
        return false;
    }
#endif
    return true;
}

bool verify_temp_file_identity(TempFileHandle const &handle, std::string const &path, std::string &error)
{
#ifdef _WIN32
    if (!handle.valid() || !handle.identity_valid) {
        error = "Temporary file identity is unavailable.";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION handle_info{};
    if (!::GetFileInformationByHandle(handle.value, &handle_info) ||
        (handle_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        handle_info.dwVolumeSerialNumber != handle.volume_serial ||
        handle_info.nFileIndexHigh != handle.file_index_high ||
        handle_info.nFileIndexLow != handle.file_index_low) {
        error = "Temporary file handle identity changed.";
        return false;
    }
    const std::wstring wide_path = wxString::FromUTF8(path).ToStdWstring();
    HANDLE check = ::CreateFileW(wide_path.c_str(), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (check == INVALID_HANDLE_VALUE) {
        error = "Could not open temporary path for identity verification: " +
                std::to_string(static_cast<unsigned long>(::GetLastError()));
        return false;
    }
    BY_HANDLE_FILE_INFORMATION path_info{};
    const bool ok = ::GetFileInformationByHandle(check, &path_info) != 0;
    ::CloseHandle(check);
    if (!ok || (path_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        path_info.dwVolumeSerialNumber != handle.volume_serial ||
        path_info.nFileIndexHigh != handle.file_index_high ||
        path_info.nFileIndexLow != handle.file_index_low) {
        error = "Temporary path does not refer to the validated file.";
        return false;
    }
    return true;
#else
    if (!handle.valid() || !handle.identity_valid || handle.dir_fd < 0 || handle.entry_name.empty()) {
        error = "Temporary file identity is unavailable.";
        return false;
    }
    struct stat handle_stat{};
    struct stat entry_stat{};
    struct stat dir_stat{};
    if (::fstat(handle.value, &handle_stat) != 0 || !S_ISREG(handle_stat.st_mode) ||
        ::fstat(handle.dir_fd, &dir_stat) != 0 ||
        ::fstatat(handle.dir_fd, handle.entry_name.c_str(), &entry_stat, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISREG(entry_stat.st_mode)) {
        error = "Temporary file identity could not be verified.";
        return false;
    }
    if (handle_stat.st_dev != handle.device || handle_stat.st_ino != handle.inode ||
        entry_stat.st_dev != handle.device || entry_stat.st_ino != handle.inode ||
        dir_stat.st_dev != handle.dir_device || dir_stat.st_ino != handle.dir_inode) {
        error = "Temporary file identity changed before publication.";
        return false;
    }
    const boost::filesystem::path dest(path);
    const boost::filesystem::path parent = dest.parent_path().empty() ? boost::filesystem::path(".") : dest.parent_path();
    struct stat parent_stat{};
    if (::stat(parent.string().c_str(), &parent_stat) != 0 ||
        parent_stat.st_dev != handle.dir_device || parent_stat.st_ino != handle.dir_inode) {
        error = "Temporary file directory changed before publication.";
        return false;
    }
    return true;
#endif
}

bool remove_owned_temp_file(std::string const &path, TempFileHandle &handle, std::string &error)
{
#ifdef _WIN32
    if (!handle.identity_valid) {
        error = "Temporary file identity is unavailable for cleanup.";
        return false;
    }
    const std::wstring wide_path = wxString::FromUTF8(path).ToStdWstring();
    HANDLE existing = ::CreateFileW(wide_path.c_str(), DELETE | FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (existing == INVALID_HANDLE_VALUE) {
        const DWORD last = ::GetLastError();
        if (last == ERROR_FILE_NOT_FOUND || last == ERROR_PATH_NOT_FOUND)
            return true;
        error = "Could not open temporary file for cleanup: " + std::to_string(static_cast<unsigned long>(last));
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = ::GetFileInformationByHandle(existing, &info) != 0;
    if (!ok || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        info.dwVolumeSerialNumber != handle.volume_serial ||
        info.nFileIndexHigh != handle.file_index_high ||
        info.nFileIndexLow != handle.file_index_low) {
        ::CloseHandle(existing);
        error = "Temporary path no longer refers to the owned file; left untouched.";
        return false;
    }
    FILE_DISPOSITION_INFO disposition{};
    disposition.DeleteFile = TRUE;
    const BOOL removed = ::SetFileInformationByHandle(existing, FileDispositionInfo, &disposition, sizeof(disposition));
    if (!removed)
        error = "Could not remove temporary file: " + std::to_string(static_cast<unsigned long>(::GetLastError()));
    ::CloseHandle(existing);
    return removed != 0;
#else
    (void) path;
    if (!handle.identity_valid || handle.dir_fd < 0 || handle.entry_name.empty()) {
        error = "Temporary file identity is unavailable for cleanup.";
        return false;
    }
    struct stat entry_stat{};
    if (::fstatat(handle.dir_fd, handle.entry_name.c_str(), &entry_stat, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT)
            return true;
        error = last_system_error();
        return false;
    }
    if (!S_ISREG(entry_stat.st_mode) ||
        entry_stat.st_dev != handle.device || entry_stat.st_ino != handle.inode) {
        error = "Temporary path no longer refers to the owned file; left untouched.";
        return false;
    }
    if (::unlinkat(handle.dir_fd, handle.entry_name.c_str(), 0) != 0 && errno != ENOENT) {
        error = last_system_error();
        return false;
    }
    return true;
#endif
}

bool replace_file_safely(TempFileHandle &handle, std::string const &from, std::string const &to, std::string &error)
{
#ifdef _WIN32
    if (!verify_temp_file_identity(handle, from, error))
        return false;
    const std::wstring wide_from   = wxString::FromUTF8(from).ToStdWstring();
    const std::wstring wide_target = wxString::FromUTF8(to).ToStdWstring();
    constexpr unsigned max_attempts = 200;
    for (unsigned attempt = 0;; ++attempt) {
        if (::MoveFileExW(wide_from.c_str(), wide_target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        const DWORD last_error = ::GetLastError();
        const bool  transient = last_error == ERROR_SHARING_VIOLATION || last_error == ERROR_LOCK_VIOLATION ||
                                last_error == ERROR_ACCESS_DENIED;
        if (!transient || attempt + 1 == max_attempts) {
            error = "MoveFileExW failed with error " + std::to_string(static_cast<unsigned long>(last_error));
            return false;
        }
        ::Sleep(10);
    }
#else
    const boost::filesystem::path dest(to);
    const std::string             dest_name = dest.filename().string();
    if (dest_name.empty() || dest_name == "." || dest_name == ".." ||
        dest_name.find_first_of("/\\") != std::string::npos) {
        error = "Destination file name is not a safe basename.";
        return false;
    }
    if (!verify_temp_file_identity(handle, from, error))
        return false;
    const boost::filesystem::path dest_parent = dest.parent_path().empty() ? boost::filesystem::path(".") : dest.parent_path();
    struct stat dest_parent_stat{};
    if (::stat(dest_parent.string().c_str(), &dest_parent_stat) != 0 ||
        dest_parent_stat.st_dev != handle.dir_device || dest_parent_stat.st_ino != handle.dir_inode) {
        error = "Destination directory changed before publication.";
        return false;
    }
    if (::renameat(handle.dir_fd, handle.entry_name.c_str(), handle.dir_fd, dest_name.c_str()) != 0) {
        error = last_system_error();
        return false;
    }
    return true;
#endif
}
char ascii_lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : char(c);
}

bool iends_with(std::string const &text, char const *suffix)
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

std::string boost_md5_hex(boost::uuids::detail::md5 &md5)
{
    boost::uuids::detail::md5::digest_type digest;
    md5.get_digest(digest);
    for (int i = 0; i < 4; ++i)
        digest[i] = boost::endian::endian_reverse(digest[i]);
    static const char digits[] = "0123456789abcdef";
    std::string       text;
    const auto        bytes = reinterpret_cast<const unsigned char *>(&digest[0]);
    for (std::size_t i = 0; i < sizeof(digest); ++i) {
        text += digits[bytes[i] >> 4];
        text += digits[bytes[i] & 15];
    }
    return text;
}

bool file_md5_hex(std::string const &path, std::string &out, std::atomic_bool const *cancelled = nullptr)
{
    boost::filesystem::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    boost::uuids::detail::md5 md5;
    char                       buffer[64 * 1024];
    while (in) {
        if (cancelled && cancelled->load())
            return false;
        in.read(buffer, sizeof(buffer));
        const std::streamsize count = in.gcount();
        if (count > 0)
            md5.process_bytes(buffer, static_cast<std::size_t>(count));
    }
    if (cancelled && cancelled->load())
        return false;
    if (!in.eof())
        return false;
    out = boost_md5_hex(md5);
    return true;
}

std::string download_path_key(std::string const &path)
{
    return boost::filesystem::path(path).lexically_normal().string();
}

PrinterFileIdentifierKind normalized_identifier_kind(std::string const &path, std::string const &name,
                                                      PrinterFileIdentifierKind kind)
{
    if (kind == PrinterFileIdentifierKind::Name)
        return PrinterFileIdentifierKind::Name;
    if (path.empty() && !name.empty())
        return PrinterFileIdentifierKind::Name;
    return PrinterFileIdentifierKind::Path;
}

std::string identifier_key(std::string const &path, std::string const &name, PrinterFileIdentifierKind kind)
{
    return normalized_identifier_kind(path, name, kind) == PrinterFileIdentifierKind::Name ? name : path;
}

std::string entry_identifier_key(PrinterFileEntry const &entry)
{
    return identifier_key(entry.path, entry.name, entry.identifier_kind);
}

PrinterFileIdentifier make_file_identifier(std::string const &path, std::string const &name,
                                           PrinterFileIdentifierKind kind)
{
    const PrinterFileIdentifierKind normalized = normalized_identifier_kind(path, name, kind);
    return PrinterFileIdentifier{normalized == PrinterFileIdentifierKind::Name ? name : path, normalized};
}

bool file_matches_identity(PrinterFileSystem::File const &file, PrinterFileSystem::FileIdentity const &identity)
{
    if (file.is_dir != identity.is_dir || file.size != identity.size || file.time != identity.modified)
        return false;
    const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
    const PrinterFileIdentifier identifier = make_file_identifier(file.path, file.name, kind);
    if (identifier.kind != identity.identifier.kind || identifier.value != identity.identifier.value)
        return false;
    return true;
}

// G-code, projects and the directories that hold them in `gcodes`; every file in `timelapse`, whose
// listing holds only the videos.
bool is_listed(PrinterFileRoot root, PrinterFileEntry const &entry)
{
    if (root == PrinterFileRoot::Timelapse)
        return !entry.is_dir;
    return entry.is_dir || iends_with(entry.path, ".gcode") || iends_with(entry.path, ".3mf");
}

std::string image_type(std::string const &image)
{
    if (image.size() >= 4 && std::memcmp(image.data(), "\x89PNG", 4) == 0)
        return "image/png";
    if (image.size() >= 2 && static_cast<unsigned char>(image[0]) == 0xFF &&
        static_cast<unsigned char>(image[1]) == 0xD8)
        return "image/jpeg";
    return {};
}

template <typename To, typename From>
To checked_time_cast(From value)
{
    static_assert(std::is_integral_v<To> && std::is_signed_v<From>);
    using ToLimits = std::numeric_limits<To>;
    if constexpr (std::is_signed_v<To>) {
        if (value > static_cast<From>(ToLimits::max()))
            return ToLimits::max();
        if (value < static_cast<From>(ToLimits::min()))
            return ToLimits::min();
    } else {
        if (value <= 0)
            return 0;
        if constexpr (sizeof(To) < sizeof(From)) {
            if (static_cast<std::uint64_t>(value) > static_cast<std::uint64_t>(ToLimits::max()))
                return ToLimits::max();
        }
    }
    return static_cast<To>(value);
}

using Once = std::shared_ptr<std::atomic_bool>;
Once make_once() { return std::make_shared<std::atomic_bool>(false); }

struct ListingAccum
{
    std::vector<PrinterFileEntry> entries;
    // Keys of the accepted entries only, so its size stays within MAX_LISTED_ENTRIES.
    std::map<std::string, std::size_t> paths;
    bool                               snapshot = false;
};

constexpr std::size_t MAX_LISTED_ENTRIES = 5000;

using ListDoneFn          = std::function<void(int result, std::vector<PrinterFileEntry> entries, bool truncated)>;
using MapListingErrorFn   = std::function<int(int)>;

void request_list_page(std::shared_ptr<IPrinterFileOperations> const &agent, std::string const &dev_id,
                       PrinterFileRoot root, std::string const &storage, std::string const &path,
                       std::shared_ptr<ListingAccum> const &accum, std::size_t offset, ListDoneFn const &done,
                       MapListingErrorFn const &map_error)
{
    if (!agent) {
        done(PrinterFileSystem::ERROR_PIPE, {}, false);
        return;
    }
    const Once once = make_once();
    auto answer = [accum, root, done](bool truncated) {
        std::vector<PrinterFileEntry> listed;
        listed.reserve(accum->entries.size());
        for (PrinterFileEntry entry : accum->entries) {
            if (!is_listed(root, entry))
                continue;
            entry.identifier_kind = normalized_identifier_kind(entry.path, entry.name, entry.identifier_kind);
            listed.push_back(std::move(entry));
        }
        done(0, std::move(listed), truncated);
    };
    auto fail = [offset, done, answer, map_error](int result) {
        if (offset == 0)
            done(map_error(result), {}, false);
        else
            answer(true);
    };
    const int sent = agent->list_printer_files(dev_id, root, storage, path, offset,
        [agent, dev_id, root, storage, path, accum, offset, once, done, answer, fail, map_error](int result, std::vector<PrinterFileEntry> page, bool truncated) {
            if (once->exchange(true))
                return;
            if (result != 0) {
                fail(result);
                return;
            }
            const std::size_t page_size = page.size();
            const std::size_t before    = accum->entries.size();
            bool              dropped   = false;
            for (PrinterFileEntry &entry : page) {
                entry.identifier_kind = normalized_identifier_kind(entry.path, entry.name, entry.identifier_kind);
                std::string key = entry_identifier_key(entry);
                if (accum->paths.find(key) != accum->paths.end())
                    continue;
                if (accum->entries.size() >= MAX_LISTED_ENTRIES) {
                    dropped = true;
                    break;
                }
                accum->paths.emplace(std::move(key), accum->entries.size());
                accum->entries.push_back(std::move(entry));
            }
            const bool incomplete = truncated || dropped;
            const bool added      = accum->entries.size() > before;
            if (!accum->snapshot && incomplete && added && accum->entries.size() < MAX_LISTED_ENTRIES) {
                request_list_page(agent, dev_id, root, storage, path, accum, offset + page_size, done, map_error);
                return;
            }
            answer(incomplete);
        });
    if (sent != 0 && !once->exchange(true))
        fail(sent);
}

} // namespace

wxDEFINE_EVENT(EVT_STATUS_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_MODE_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_FILE_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_SELECT_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_THUMBNAIL, wxCommandEvent);
wxDEFINE_EVENT(EVT_DOWNLOAD, wxCommandEvent);

wxDEFINE_EVENT(EVT_FILE_CALLBACK, wxCommandEvent);

// The picture of a directory in a model listing.
static wxBitmap folder_thumbnail;
static std::map<std::string, wxBitmap> placeholder_thumbnails;

static wxBitmap load_placeholder(std::string const &name)
{
    Slic3r::GUI::BitmapCache cache;
    wxBitmap *loaded = cache.load_svg(name, 0, 0);
    if (!loaded)
        return {};
    wxBitmap bitmap = *loaded;
#ifdef __APPLE__
    bitmap = wxBitmap(bitmap.ConvertToImage(), -1, 1);
#endif
    return bitmap;
}

static wxBitmap placeholder_thumbnail(std::string const &asset)
{
    const std::string key = asset.empty() ? "printer_file_neutral" : asset;
    auto              it  = placeholder_thumbnails.find(key);
    if (it != placeholder_thumbnails.end())
        return it->second;
    wxBitmap bitmap = load_placeholder(key);
    if (!bitmap.IsOk() && key != "printer_file_neutral") {
        auto neutral = placeholder_thumbnails.find("printer_file_neutral");
        if (neutral == placeholder_thumbnails.end()) {
            neutral = placeholder_thumbnails.emplace("printer_file_neutral", load_placeholder("printer_file_neutral")).first;
        }
        bitmap = neutral->second;
    }
    placeholder_thumbnails.emplace(key, bitmap);
    return bitmap;
}

static void ensure_placeholder_thumbnails()
{
    if (!folder_thumbnail.IsOk())
        folder_thumbnail = load_placeholder("printer_folder");
    placeholder_thumbnail({});
}

static std::map<int, std::string> error_messages = {
    {PrinterFileSystem::ERROR_PIPE, L("Reconnecting the printer, the operation cannot be completed immediately, please try again later.")},
    {PrinterFileSystem::ERROR_RES_BUSY, L("The device cannot handle more conversations. Please retry later.")},
    {PrinterFileSystem::ERROR_TIME_OUT, L("Timeout, please try again.")},
    {PrinterFileSystem::FILE_NO_EXIST, L("File does not exist.")},
    {PrinterFileSystem::FILE_CHECK_ERR, L("File checksum error. Please retry.")},
    {PrinterFileSystem::FILE_TYPE_ERR, L("Not supported on the current printer version.")},
    {PrinterFileSystem::STORAGE_UNAVAILABLE, L("Please check if the storage is inserted into the printer.\nIf it still cannot be read, you can try formatting the storage.")},
    {PrinterFileSystem::API_VERSION_UNSUPPORT, L("The firmware version of the printer is too low. Please update the firmware and try again.")},
    {PrinterFileSystem::FILE_EXIST, L("The file already exists, do you want to replace it?")},
    {PrinterFileSystem::STORAGE_SPACE_NOT_ENOUGH, L("Insufficient storage space, please clear the space and try again.")},
    {PrinterFileSystem::FILE_CREATE_ERR, L("File creation failed, please try again.")},
    {PrinterFileSystem::FILE_WRITE_ERR, L("File write failed, please try again.")},
    {PrinterFileSystem::MD5_COMPARE_ERR, L("MD5 verification failed, please try again.")},
    {PrinterFileSystem::FILE_RENAME_ERR, L("File renaming failed, please try again.")},
    {PrinterFileSystem::SEND_ERR, L("File upload failed, please try again.")},
    {PrinterFileSystem::PRINTER_UPDATE_REQUIRED, L("OrcaSonar on the printer is too old to send files through OrcaCloud. Please update OrcaSonar, then try again.")}
};

struct PrinterFileSystem::DownloadActivity
{
    std::shared_ptr<Download> download;
    std::pair<FileType, std::string> list_type;
    boost::uint64_t           expected_size = 0;
    std::atomic<bool>         cancelled{false};
    std::atomic<bool>         finished{false};
    std::atomic<bool>         done_once{false};
    std::atomic<bool>         published{false};
    std::atomic<int>          io_error{0};
    std::atomic<boost::uint64_t> received{0};
    std::mutex                mutex;
    std::string               error;
    std::string               checksum;
    std::string               temp_path;

    void remove_temp();
    ~DownloadActivity();
};

struct PrinterFileSystem::CheckRequest
{
    FileIdentity          identity;
    std::uint64_t         list_generation = 0;
    std::string           path_key;
    std::string           local_path;
    bool                  has_expected_digest = false;
    std::string           expected_digest;
    std::uint64_t         state_version = 0;
    bool                  valid         = false;
    std::shared_ptr<std::atomic_bool> cancelled;
    std::function<void(std::optional<std::string>)> done;
};

struct PrinterFileSystem::FetchModelActivity
{
    std::atomic<bool> finished{false};
    std::uint64_t     attach_generation = 0;
    std::function<void(int, std::string const &)> callback;
};

struct PrinterFileSystem::DeleteActivity
{
    struct Target
    {
        FileIdentity identity;
        bool         resolved = false;
        bool         success  = false;
    };
    struct Group
    {
        PrinterFileRoot            root = PrinterFileRoot::GCodes;
        PrinterFileIdentifierKind  kind = PrinterFileIdentifierKind::Path;
        std::vector<Target>        targets;
    };

    std::uint64_t       attach_generation = 0;
    bool                batch = false;
    std::vector<Group>  groups;
    std::size_t         next = 0;
};

struct PrinterFileSystem::FocusRunner : public std::enable_shared_from_this<FocusRunner>
{
    struct Item
    {
        File                 source;
        PrinterFileRoot      root = PrinterFileRoot::GCodes;
        PrinterFileIdentifier identifier;
        bool                 wants_metadata = false;
        bool                 wants_thumbnail = false;
        bool                 metadata_ok = false;
        PrinterFileMetadata  metadata;
        bool                 thumbnail_done = false;
        bool                 completed = false;
    };

    boost::weak_ptr<PrinterFileSystem>             weak;
    std::uint64_t                                  attach_generation = 0;
    std::uint64_t                                  list_generation = 0;
    int                                            file_type = F_INVALID_TYPE;
    std::string                                    file_storage;
    std::string                                    directory;
    std::shared_ptr<IPrinterFileOperations>        agent;
    std::string                                    dev_id;
    std::vector<Item>                              items;
    std::map<std::string, Slic3r::PrinterFileMetadataEntry> metadata_done;
    std::vector<std::size_t>                       metadata_order;
    std::size_t                                    metadata_next = 0;
    int                                            metadata_attempts = 0;

    bool is_current(PrinterFileSystem &fs) const
    {
        const std::string current_directory = fs.m_file_type == F_MODEL ? fs.m_directory : std::string();
        return fs.m_focus_activity.get() == this && fs.m_attach_generation == attach_generation &&
               fs.m_list_generation == list_generation && !fs.m_quit && fs.m_file_type == file_type &&
               fs.m_file_storage == file_storage && current_directory == directory;
    }

    std::optional<std::size_t> locate(PrinterFileSystem &fs, File const &source) const
    {
        const PrinterFileIdentifierKind kind = normalized_identifier_kind(source.path, source.name, source.identifier_kind);
        const PrinterFileIdentifier identifier = make_file_identifier(source.path, source.name, kind);
        for (std::size_t i = 0; i < fs.m_file_list.size(); ++i) {
            File const &file = fs.m_file_list[i];
            if (file.is_dir != source.is_dir || file.size != source.size || file.time != source.time)
                continue;
            const PrinterFileIdentifierKind file_kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
            const PrinterFileIdentifier file_identifier = make_file_identifier(file.path, file.name, file_kind);
            if (file_identifier.kind == identifier.kind && file_identifier.value == identifier.value)
                return i;
        }
        return std::nullopt;
    }

    void start();
    void start_metadata();
    void dispatch_metadata_next();
    void request_metadata_batch(std::vector<std::string> const &paths);
    void finish_metadata();
    void apply_metadata(PrinterFileSystem &fs, std::size_t index);
    void on_metadata_single(PrinterFileSystem &fs, std::size_t index, int result, PrinterFileMetadata meta);
    void on_metadata_batch(PrinterFileSystem &fs, PrinterFileMetadataBatch const &outcome);
    void dispatch_next_thumbnail();
    void on_thumbnail(PrinterFileSystem &fs, std::size_t index, int result, std::string image);
    void finish_item(PrinterFileSystem &fs, std::size_t index);
    void complete();
};

void PrinterFileSystem::FocusRunner::start()
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    bool any_metadata = false;
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].wants_metadata)
            any_metadata = true;
    if (any_metadata)
        start_metadata();
    else
        finish_metadata();
}

void PrinterFileSystem::FocusRunner::start_metadata()
{
    metadata_order.clear();
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].wants_metadata && !items[i].source.path.empty())
            metadata_order.push_back(i);
    if (metadata_order.empty()) {
        finish_metadata();
        return;
    }
    metadata_next = 0;
    if (metadata_order.size() > 1 && agent && agent->supports_files_batch(dev_id)) {
        std::vector<std::string> paths;
        paths.reserve(metadata_order.size());
        for (std::size_t index : metadata_order)
            paths.push_back(items[index].source.path);
        request_metadata_batch(paths);
        return;
    }
    dispatch_metadata_next();
}

void PrinterFileSystem::FocusRunner::dispatch_metadata_next()
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    while (metadata_next < metadata_order.size()) {
        const std::size_t index = metadata_order[metadata_next];
        Item const &item = items[index];
        if (item.source.path.empty()) {
            ++metadata_next;
            continue;
        }
        if (!agent) {
            ++metadata_next;
            continue;
        }
        const Once once = make_once();
        auto weak_fs = weak;
        std::weak_ptr<FocusRunner> weak_runner = shared_from_this();
        auto finish = [weak_fs, weak_runner, index, once](int result, PrinterFileMetadata meta) {
            if (once->exchange(true))
                return;
            if (auto locked = weak_fs.lock()) {
                locked->PostCallback([weak_fs, weak_runner, index, result, meta = std::move(meta)]() mutable {
                    if (auto self = weak_fs.lock()) {
                        if (auto runner = weak_runner.lock())
                            runner->on_metadata_single(*self, index, result, std::move(meta));
                    }
                });
            }
        };
        const std::string path = item.source.path;
        const int sent = agent->get_printer_file_metadata(dev_id, path,
            [finish](int result, PrinterFileMetadata meta) mutable { finish(result, std::move(meta)); });
        if (sent != 0)
            finish(sent, {});
        return;
    }
    finish_metadata();
}

void PrinterFileSystem::FocusRunner::request_metadata_batch(std::vector<std::string> const &paths)
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    if (paths.empty()) {
        finish_metadata();
        return;
    }
    if (!agent) {
        finish_metadata();
        return;
    }
    const Once once = make_once();
    auto weak_fs = weak;
    std::weak_ptr<FocusRunner> weak_runner = shared_from_this();
    auto finish = [weak_fs, weak_runner, once](PrinterFileMetadataBatch const &outcome) {
        if (once->exchange(true))
            return;
        if (auto locked = weak_fs.lock()) {
            locked->PostCallback([weak_fs, weak_runner, outcome]() {
                if (auto self = weak_fs.lock()) {
                    if (auto runner = weak_runner.lock())
                        runner->on_metadata_batch(*self, outcome);
                }
            });
        }
    };
    const int sent = agent->get_printer_file_metadata_batch(dev_id, PrinterFileRoot::GCodes, paths,
        [finish](PrinterFileMetadataBatch const &outcome) { finish(outcome); });
    if (sent != 0) {
        PrinterFileMetadataBatch outcome;
        outcome.request_result = PrinterFileSystem::ERROR_PIPE;
        finish(outcome);
    }
}

void PrinterFileSystem::FocusRunner::on_metadata_single(PrinterFileSystem &fs, std::size_t index, int result,
                                                        PrinterFileMetadata meta)
{
    if (!is_current(fs))
        return;
    Item &item = items[index];
    PrinterFileMetadataEntry entry;
    entry.path   = item.source.path;
    entry.result = result;
    entry.meta   = meta;
    metadata_done.emplace(entry.path, std::move(entry));
    ++metadata_next;
    dispatch_metadata_next();
}

void PrinterFileSystem::FocusRunner::on_metadata_batch(PrinterFileSystem &fs, PrinterFileMetadataBatch const &outcome)
{
    if (!is_current(fs))
        return;
    auto wanted = [this](std::string const &path) {
        for (std::size_t index : metadata_order)
            if (items[index].source.path == path)
                return true;
        return false;
    };
    for (PrinterFileMetadataEntry const &entry : outcome.results) {
        if (wanted(entry.path))
            metadata_done.emplace(entry.path, entry);
    }
    std::vector<std::string> deferred;
    for (std::string const &path : outcome.deferred) {
        if (!wanted(path))
            continue;
        if (metadata_done.count(path) == 0 &&
            std::find(deferred.begin(), deferred.end(), path) == deferred.end())
            deferred.push_back(path);
    }
    if (!deferred.empty() && ++metadata_attempts < 8) {
        request_metadata_batch(deferred);
        return;
    }
    finish_metadata();
}

void PrinterFileSystem::FocusRunner::apply_metadata(PrinterFileSystem &fs, std::size_t index)
{
    Item &item = items[index];
    const std::optional<std::size_t> file_index = locate(fs, item.source);
    if (!file_index)
        return;
    File &file = fs.m_file_list[*file_index];
    if (item.metadata_ok) {
        file.metadata.clear();
        PrinterFileSystem::ParseMetadata(file, item.metadata);
    } else {
        file.metadata.clear();
    }
    fs.SendChangedEvent(EVT_THUMBNAIL, *file_index, file.name);
}

void PrinterFileSystem::FocusRunner::finish_metadata()
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    for (std::size_t i = 0; i < items.size(); ++i) {
        Item &item = items[i];
        if (item.wants_metadata) {
            auto it = metadata_done.find(item.source.path);
            if (it != metadata_done.end() && it->second.result == 0) {
                item.metadata_ok = true;
                item.metadata    = it->second.meta;
            } else {
                item.metadata_ok = false;
            }
            apply_metadata(*fs, i);
        }
    }
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (!items[i].wants_thumbnail)
            finish_item(*fs, i);
    }
    dispatch_next_thumbnail();
}

void PrinterFileSystem::FocusRunner::finish_item(PrinterFileSystem &fs, std::size_t index)
{
    Item &item = items[index];
    if (item.completed)
        return;
    item.completed = true;
    const std::optional<std::size_t> file_index = locate(fs, item.source);
    if (!file_index)
        return;
    File &file = fs.m_file_list[*file_index];
    file.flags |= FF_THUMNAIL;
}

void PrinterFileSystem::FocusRunner::dispatch_next_thumbnail()
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    for (std::size_t i = 0; i < items.size(); ++i) {
        Item &item = items[i];
        if (!item.wants_thumbnail || item.completed || item.thumbnail_done)
            continue;
        if (!agent) {
            finish_item(*fs, i);
            continue;
        }
        const std::optional<std::size_t> file_index = locate(*fs, item.source);
        if (!file_index) {
            item.thumbnail_done = true;
            finish_item(*fs, i);
            continue;
        }
        std::string thumbnail;
        if (item.wants_metadata && item.metadata_ok)
            thumbnail = item.metadata.thumbnail;
        const Once once = make_once();
        auto weak_fs = weak;
        std::weak_ptr<FocusRunner> weak_runner = shared_from_this();
        auto finish = [weak_fs, weak_runner, i, once](int result, std::string image) {
            if (once->exchange(true))
                return;
            if (auto locked = weak_fs.lock()) {
                locked->PostCallback([weak_fs, weak_runner, i, result, image = std::move(image)]() mutable {
                    if (auto self = weak_fs.lock()) {
                        if (auto runner = weak_runner.lock())
                            runner->on_thumbnail(*self, i, result, std::move(image));
                    }
                });
            }
        };
        const int sent = agent->get_printer_file_thumbnail(dev_id, item.root, item.identifier, thumbnail,
            [finish](int result, std::string image) mutable { finish(result, std::move(image)); });
        if (sent != 0)
            finish(sent, {});
        return;
    }
    complete();
}

void PrinterFileSystem::FocusRunner::on_thumbnail(PrinterFileSystem &fs, std::size_t index, int result, std::string image)
{
    if (!is_current(fs))
        return;
    Item &item = items[index];
    item.thumbnail_done = true;
    const std::optional<std::size_t> file_index = locate(fs, item.source);
    if (file_index) {
        File &file = fs.m_file_list[*file_index];
        wxBitmap bitmap;
        if (result == 0 && !image.empty()) {
            std::string mime = image_type(image);
            if (mime.empty())
                mime = "image/jpeg";
            wxMemoryInputStream mis(image.data(), image.size());
            wxImage image_obj(mis, wxString::FromUTF8(mime));
            if (image_obj.IsOk())
                bitmap = wxBitmap(image_obj);
            else
                BOOST_LOG_TRIVIAL(info) << "PrinterFileSystem: parse thumbnail failed " << image.size() << " " << mime;
        }
        if (bitmap.IsOk()) {
            file.thumbnail = bitmap;
            fs.SendChangedEvent(EVT_THUMBNAIL, *file_index, file.name);
        }
        file.flags |= FF_THUMNAIL;
    }
    finish_item(fs, index);
    dispatch_next_thumbnail();
}

void PrinterFileSystem::FocusRunner::complete()
{
    auto fs = weak.lock();
    if (!fs || !is_current(*fs))
        return;
    fs->m_task_flags &= ~FF_THUMNAIL;
    if (fs->m_focus_activity.get() == this)
        fs->m_focus_activity.reset();
    fs->UpdateFocusThumbnail();
}

int PrinterFileSystem::listing_error(int result) noexcept
{
    switch (Slic3r::classify_printer_file_error(result)) {
    case Slic3r::PrinterFileError::None:
        return SUCCESS;
    case Slic3r::PrinterFileError::Connection:
        return ERROR_PIPE;
    case Slic3r::PrinterFileError::NotFound:
        return FILE_NO_EXIST;
    case Slic3r::PrinterFileError::Unsupported:
        return FILE_TYPE_ERR;
    case Slic3r::PrinterFileError::InvalidReply:
        return ERROR_JSON;
    case Slic3r::PrinterFileError::Cancelled:
        return ERROR_CANCEL;
    case Slic3r::PrinterFileError::UpdateRequired:
        return PRINTER_UPDATE_REQUIRED;
    case Slic3r::PrinterFileError::Checksum:
    case Slic3r::PrinterFileError::Other:
    default:
        break;
    }
    switch (result) {
    case ERROR_PIPE:
    case ERROR_JSON:
    case ERROR_CANCEL:
    case FILE_NO_EXIST:
    case FILE_TYPE_ERR:
    case ERROR_LIST:
        return result;
    default:
        return ERROR_LIST;
    }
}

PrinterFileSystem::PrinterFileSystem()
    : m_check_timer(this)
{
    ensure_placeholder_thumbnails();
    Bind(wxEVT_TIMER, &PrinterFileSystem::OnCheckTimer, this, m_check_timer.GetId());
}

PrinterFileSystem::~PrinterFileSystem()
{
    m_check_timer.Stop();
    if (m_check_worker) {
        CancelPendingChecks();
        m_check_worker->cancel_all();
        m_check_worker.reset();
    }
    Detach();
}

void PrinterFileSystem::OnCheckTimer(wxTimerEvent &)
{
    if (m_check_worker)
        m_check_worker->process_events();
    if (!m_check_worker || m_check_worker->is_idle())
        m_check_timer.Stop();
}

void PrinterFileSystem::SetFileType(FileType type, std::string const &storage)
{
    if (m_file_type == type && m_file_storage == storage)
        return;
    ++m_list_generation;
    CancelFocusPreview();
    CancelPendingChecks();
    // Targets already dispatched remain in the activity; abandon pending work beyond its batch.
    for (File &file : m_file_list)
        file.flags &= ~FF_DELETED;
    SelectAll(false);
    assert(m_file_list_cache[std::make_pair(m_file_type, m_file_storage)].empty());
    m_file_list.swap(m_file_list_cache[{m_file_type, m_file_storage}]);
    std::swap(m_file_type, type);
    m_file_storage = storage;
    m_file_list.swap(m_file_list_cache[{m_file_type, m_file_storage}]);
    InvalidateFileIdentityIndex();
    m_lock_start = m_lock_end = 0;
    BuildGroups();
    UpdateGroupSelect();
    SendChangedEvent(EVT_FILE_CHANGED);
    if (type == F_INVALID_TYPE)
        return;
    if (!m_connection_ready)
        return;
    m_status = Status::ListSyncing;
    SendChangedEvent(EVT_STATUS_CHANGED, m_status);
}

void PrinterFileSystem::SetGroupMode(GroupMode mode)
{
    if (this->m_group_mode == mode)
        return;
    this->m_group_mode = mode;
    m_lock_start = m_lock_end = 0;
    UpdateGroupSelect();
    SendChangedEvent(EVT_MODE_CHANGED);
}

size_t PrinterFileSystem::EnterSubGroup(size_t index)
{
    if (m_group_mode == G_NONE)
        return index;
    index = m_group_mode == G_YEAR ? m_group_year[index] : m_group_month[index];
    SetGroupMode((GroupMode)(m_group_mode - 1));
    return index;
}

void PrinterFileSystem::ApplyListing(FileType type, std::string const &storage, std::string const &directory, bool directories,
                                     std::string const &placeholder_asset, std::uint64_t generation, int result,
                                     std::vector<PrinterFileEntry> entries, bool truncated)
{
    // A list of another type, storage or directory, or one superseded by a newer request, is stale:
    // neither its entries nor its error may touch the view now shown.
    if (generation != m_list_generation || type != m_file_type || storage != m_file_storage ||
        directory != (directories && m_file_type == F_MODEL ? m_directory : std::string()))
        return;
    if (result == 0 && type > F_TIMELAPSE) {
        for (auto const &entry : entries)
            if (entry.path.empty()) {
                result = FILE_TYPE_ERR;
                break;
            }
    }
    if (result != 0) {
        m_last_error = result;
        m_status = Status::Failed;
        if (result == ERROR_PIPE) {
            // A dropped transfer/tunnel is a connection failure: let Retry reconnect and list again.
            m_connection_ready = false;
            m_retry_listing    = true;
        }
        m_list_truncated = false;
        m_file_list.clear();
        InvalidateFileIdentityIndex();
        BuildGroups();
        UpdateGroupSelect();
        SendChangedEvent(EVT_STATUS_CHANGED, m_status, "", result);
        SendChangedEvent(EVT_FILE_CHANGED);
        return;
    }
    m_retry_listing = false;
    m_prepare_auto_retry_used       = false;
    m_prepare_failure_retry_pending = false;
    const PrinterFileRoot root = type == F_TIMELAPSE ? PrinterFileRoot::Timelapse : PrinterFileRoot::GCodes;
    if (type != F_VIDEO) {
        for (auto it = m_known_files.begin(); it != m_known_files.end();) {
            if (it->second.root == root)
                it = m_known_files.erase(it);
            else
                ++it;
        }
        for (auto const &entry : entries) {
            if (entry.is_dir)
                continue;
            const PrinterFileIdentifierKind kind = normalized_identifier_kind(entry.path, entry.name, entry.identifier_kind);
            KnownFile known;
            known.root            = root;
            known.size            = entry.size;
            known.identifier_kind = kind;
            m_known_files[identifier_key(entry.path, entry.name, kind)] = known;
        }
    }
    FileList list;
    list.reserve(entries.size());
    for (auto const &entry : entries) {
        File ff = {entry.name, entry.path, checked_time_cast<time_t>(entry.modified), entry.size, 0};
        ff.is_dir          = entry.is_dir;
        ff.identifier_kind = normalized_identifier_kind(entry.path, entry.name, entry.identifier_kind);
        list.push_back(std::move(ff));
    }
    m_list_truncated = truncated;
    m_file_list.swap(list);
    const wxBitmap placeholder = placeholder_thumbnail(placeholder_asset);
    for (auto &file : m_file_list) {
        file.thumbnail = file.is_dir ? folder_thumbnail : placeholder;
        // A directory has no picture or metadata to ask for.
        if (file.is_dir)
            file.flags |= FF_THUMNAIL;
    }
    std::sort(m_file_list.begin(), m_file_list.end());
    auto iter1 = m_file_list.begin();
    auto end1  = m_file_list.end();
    auto iter2 = list.begin();
    auto end2  = list.end();
    while (iter1 != end1 && iter2 != end2) {
        if (*iter1 < *iter2) {
            ++iter1;
        } else if (*iter2 < *iter1) {
            ++iter2;
        } else {
            if (file_matches_identity(*iter2, MakeFileIdentity(*iter1))) {
                iter1->thumbnail = iter2->thumbnail;
                iter1->flags     = iter2->flags;
                if (!iter1->thumbnail.IsOk())
                    iter1->flags &= ~FF_THUMNAIL;
                iter1->download   = iter2->download;
                iter1->local_path = iter2->local_path;
                iter1->metadata   = iter2->metadata;
            }
            ++iter1;
            ++iter2;
        }
    }
    InvalidateFileIdentityIndex();
    BuildGroups();
    UpdateGroupSelect();
    m_select_count = 0;
    for (File const &file : m_file_list)
        if (file.IsSelect())
            ++m_select_count;
    m_last_error = 0;
    m_status = Status::ListReady;
    SendChangedEvent(EVT_STATUS_CHANGED, m_status);
    SendChangedEvent(EVT_FILE_CHANGED);
    if ((m_task_flags & FF_DOWNLOAD) == 0)
        DownloadNextFile();
}

void PrinterFileSystem::ListAllFiles()
{
    const FileType type        = m_file_type;
    const std::string storage  = m_file_storage;
    const bool     directories = m_options.directories;
    const std::string placeholder = m_options.placeholder_asset;
    const std::string directory = directories && type == F_MODEL ? m_directory : std::string();
    ++m_list_generation;
    CancelFocusPreview();
    CancelPendingChecks();
    const std::uint64_t list_generation = m_list_generation;
    auto weak = weak_from_this();
    const std::uint64_t generation = m_attach_generation;
    auto deliver = [weak, generation, list_generation, type, storage, directory, directories, placeholder](int result, std::vector<PrinterFileEntry> entries, bool truncated) {
        if (auto self = weak.lock()) {
            self->PostCallback([weak, generation, list_generation, type, storage, directory, directories, placeholder, result, entries = std::move(entries), truncated]() mutable {
                if (auto fs = weak.lock()) {
                    if (fs->m_attach_generation != generation || fs->m_quit)
                        return;
                    fs->ApplyListing(type, storage, directory, directories, placeholder, list_generation, result, std::move(entries), truncated);
                }
            });
        }
    };
    if (!m_connection_ready || !m_operations) {
        deliver(ERROR_PIPE, {}, false);
        if (!m_stopped)
            Retry();
        return;
    }
    m_retry_listing = false;
    if (type == F_VIDEO) {
        deliver(SUCCESS, {}, false);
        return;
    }
    const PrinterFileRoot root = type == F_TIMELAPSE ? PrinterFileRoot::Timelapse : PrinterFileRoot::GCodes;
    const std::string     path = root == PrinterFileRoot::GCodes ? directory : std::string();
    std::shared_ptr<IPrinterFileOperations> agent = m_operations;
    const std::string dev_id = m_dev_id;
    auto accum = std::make_shared<ListingAccum>();
    accum->snapshot = m_storage_capabilities.files.list_is_snapshot;
    auto map_error = [](int result) -> int {
        return PrinterFileSystem::listing_error(result);
    };
    request_list_page(agent, dev_id, root, storage, path, accum, 0,
        [deliver](int result, std::vector<PrinterFileEntry> entries, bool truncated) {
            deliver(result, std::move(entries), truncated);
        }, map_error);
}

void PrinterFileSystem::SchedulePendingListing()
{
    if (!m_retry_listing)
        return;
    auto weak = weak_from_this();
    const std::uint64_t generation = m_attach_generation;
    PostCallback([weak, generation]() {
        if (auto fs = weak.lock()) {
            if (fs->m_attach_generation != generation || fs->m_quit || !fs->m_retry_listing)
                return;
            fs->ListAllFiles();
        }
    });
}

void PrinterFileSystem::EnterDirectory(std::string const &path)
{
    if (m_directory == path)
        return;
    ++m_list_generation;
    CancelFocusPreview();
    CancelPendingChecks();
    m_directory = path;
    SelectAll(false);
    m_file_list.clear();
    InvalidateFileIdentityIndex();
    m_list_truncated = false;
    m_lock_start = m_lock_end = 0;
    BuildGroups();
    UpdateGroupSelect();
    SendChangedEvent(EVT_FILE_CHANGED);
    if (!m_connection_ready || m_file_type != F_MODEL)
        return;
    m_status = Status::ListSyncing;
    SendChangedEvent(EVT_STATUS_CHANGED, m_status);
}

std::string PrinterFileSystem::ParentDirectory(std::string const &path)
{
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string PrinterFileSystem::JoinPath(std::string const &directory, std::string const &name)
{
    return directory.empty() ? name : directory + "/" + name;
}

PrinterFileSystem::FileIdentity PrinterFileSystem::MakeFileIdentity(File const &file) const
{
    FileIdentity identity;
    identity.attach_generation = m_attach_generation;
    identity.type              = m_file_type;
    identity.storage           = m_file_storage;
    identity.directory         = m_file_type == F_MODEL ? m_directory : std::string();
    const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
    identity.identifier = make_file_identifier(file.path, file.name, kind);
    identity.size       = file.size;
    identity.modified   = file.time;
    identity.is_dir     = file.is_dir;
    return identity;
}

std::vector<PrinterFileSystem::FileIdentity> PrinterFileSystem::CaptureFiles(size_t index) const
{
    std::vector<FileIdentity> captured;
    if (index == size_t(-1)) {
        for (File const &file : m_file_list)
            if ((file.flags & FF_SELECT) != 0)
                captured.push_back(MakeFileIdentity(file));
    } else if (index < GetCount()) {
        captured.push_back(MakeFileIdentity(GetFile(index)));
    }
    return captured;
}

std::optional<size_t> PrinterFileSystem::ResolveFile(FileIdentity const &identity) const
{
    if (identity.attach_generation != m_attach_generation || identity.type != m_file_type ||
        identity.storage != m_file_storage ||
        identity.directory != (m_file_type == F_MODEL ? m_directory : std::string()))
        return std::nullopt;
    if (!m_file_identity_index_valid) {
        m_file_identity_index.clear();
        for (size_t i = 0; i < m_file_list.size(); ++i) {
            File const &file = m_file_list[i];
            const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
            const PrinterFileIdentifier identifier = make_file_identifier(file.path, file.name, kind);
            m_file_identity_index.emplace(std::make_pair(identifier.kind, identifier.value), i);
        }
        m_file_identity_index_valid = true;
    }
    auto it = m_file_identity_index.find(std::make_pair(identity.identifier.kind, identity.identifier.value));
    if (it == m_file_identity_index.end() || it->second >= m_file_list.size())
        return std::nullopt;
    File const &file = m_file_list[it->second];
    if (!file_matches_identity(file, identity))
        return std::nullopt;
    return it->second;
}

bool PrinterFileSystem::DeleteFiles(std::vector<FileIdentity> const &files)
{
    if (files.empty() || m_quit)
        return false;
    std::vector<size_t> indexes;
    indexes.reserve(files.size());
    std::vector<bool> seen(m_file_list.size(), false);
    for (FileIdentity const &identity : files) {
        const std::optional<size_t> index = ResolveFile(identity);
        if (!index)
            return false;
        if (seen[*index])
            continue;
        seen[*index] = true;
        indexes.push_back(*index);
    }
    bool added = false;
    for (size_t index : indexes) {
        File &file = m_file_list[index];
        if ((file.flags & FF_DELETED) != 0)
            continue;
        file.flags |= FF_DELETED;
        added = true;
    }
    if (added && (m_task_flags & FF_DELETED) == 0)
        DeleteFilesContinue();
    return true;
}

void PrinterFileSystem::DeleteFiles(size_t index)
{
    DeleteFiles(CaptureFiles(index));
}

struct PrinterFileSystem::Download : Progress
{
    size_t                      index;
    std::string                 name;
    std::string                 path;
    std::string                 local_path;
    std::string                 error;
    TempFileHandle              temp;
    boost::uuids::detail::md5   boost_md5;
};

void PrinterFileSystem::DownloadActivity::remove_temp()
{
    std::string path;
    {
        std::lock_guard<std::mutex> lock(mutex);
        path.swap(temp_path);
    }
    if (path.empty())
        return;
    std::string remove_error;
    bool        removed = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (download)
            removed = remove_owned_temp_file(path, download->temp, remove_error);
    }
    if (!removed) {
        if (!remove_error.empty())
            wxLogWarning("PrinterFileSystem::Download cleanup error: %s\n", wxString::FromUTF8(remove_error));
        std::lock_guard<std::mutex> lock(mutex);
        if (temp_path.empty())
            temp_path = path;
    }
}

PrinterFileSystem::DownloadActivity::~DownloadActivity()
{
    if (!published.load()) {
        remove_temp();
        if (download)
            download->temp.close_quietly();
    }
}

void PrinterFileSystem::DownloadFiles(size_t index, std::string const &path)
{
    if (index == (size_t) -1) {
        size_t n = 0;
        for (size_t i = 0; i < m_file_list.size(); ++i) {
            auto &file = m_file_list[i];
            if ((file.flags & FF_SELECT) == 0) continue;
            if ((file.flags & FF_DOWNLOAD) != 0 && file.DownloadProgress() >= -1) continue;
            file.flags |= FF_DOWNLOAD;
            std::shared_ptr<Download> download(new Download);
            download->progress = -1;
            download->local_path = (boost::filesystem::path(path) / safe_download_filename(file.name)).string();
            file.download = download;
            CancelPendingCheck(download_path_key(download->local_path));
            ++n;
        }
        if (n == 0) return;
    } else {
        if (index >= m_file_list.size())
            return;
        auto &file = m_file_list[index];
        if ((file.flags & FF_DOWNLOAD) != 0 && file.DownloadProgress() >= -1)
            return;
        file.flags |= FF_DOWNLOAD;
        std::shared_ptr<Download> download(new Download);
        download->progress   = -1;
        download->local_path = (boost::filesystem::path(path) / safe_download_filename(file.name)).string();
        file.download        = download;
        CancelPendingCheck(download_path_key(download->local_path));
    }
    boost::filesystem::create_directories(path);
    if ((m_task_flags & FF_DOWNLOAD) == 0)
        DownloadNextFile();
}

void PrinterFileSystem::CancelPendingCheck(std::string const &path_key)
{
    auto it = m_check_requests.find(path_key);
    if (it == m_check_requests.end())
        return;
    it->second->cancelled->store(true);
    m_check_requests.erase(it);
}

void PrinterFileSystem::CancelPendingChecks()
{
    for (auto &entry : m_check_requests)
        entry.second->cancelled->store(true);
    m_check_requests.clear();
    if (m_check_worker)
        m_check_worker->cancel_all();
}

void PrinterFileSystem::BumpDownloadState(std::string const &path_key)
{
    ++m_download_state_versions[path_key];
    CancelPendingCheck(path_key);
}

void PrinterFileSystem::StartCheck(FileIdentity identity, std::string local_path,
                                   std::function<void(std::optional<std::string>)> done)
{
    if (!m_check_worker)
        m_check_worker = std::make_unique<Slic3r::GUI::BoostThreadWorker>(nullptr, "printer_file_check");
    auto request = std::make_shared<CheckRequest>();
    request->identity         = std::move(identity);
    request->list_generation  = m_list_generation;
    request->path_key         = download_path_key(local_path);
    request->local_path       = std::move(local_path);
    request->cancelled        = std::make_shared<std::atomic_bool>(false);
    request->done             = std::move(done);
    if (auto digest = m_downloaded_checksums.find(request->path_key); digest != m_downloaded_checksums.end()) {
        request->has_expected_digest = true;
        request->expected_digest     = digest->second;
    }
    if (auto version = m_download_state_versions.find(request->path_key); version != m_download_state_versions.end())
        request->state_version = version->second;
    CancelPendingCheck(request->path_key);
    m_check_requests[request->path_key] = request;
    auto weak = weak_from_this();
    const bool queued = Slic3r::GUI::queue_job(*m_check_worker,
        [request](Slic3r::GUI::Job::Ctl &ctl) {
            if (request->cancelled->load() || ctl.was_canceled())
                return;
            boost::system::error_code ec;
            const boost::filesystem::path local(request->local_path);
            bool valid = boost::filesystem::exists(local, ec) && !ec;
            if (valid) {
                ec.clear();
                valid = boost::filesystem::file_size(local, ec) == request->identity.size && !ec;
            }
            if (valid && request->has_expected_digest) {
                std::string digest;
                valid = file_md5_hex(request->local_path, digest, request->cancelled.get()) &&
                        boost::algorithm::iequals(digest, request->expected_digest);
            }
            if (request->cancelled->load() || ctl.was_canceled())
                return;
            request->valid = valid;
        },
        [weak, request](bool canceled, std::exception_ptr &eptr) {
            if (eptr) {
                BOOST_LOG_TRIVIAL(warning) << "PrinterFileSystem: local download verification failed";
                eptr = nullptr;
                return;
            }
            if (canceled || request->cancelled->load())
                return;
            if (auto self = weak.lock())
                self->ApplyCheckResult(request, request->valid);
        });
    if (!queued) {
        CancelPendingCheck(request->path_key);
        return;
    }
    if (!m_check_timer.IsRunning())
        m_check_timer.Start(10);
}

void PrinterFileSystem::ApplyCheckResult(std::shared_ptr<CheckRequest> const &request, bool valid)
{
    if (!request || request->cancelled->load() || m_quit)
        return;
    if (request->identity.attach_generation != m_attach_generation ||
        request->list_generation != m_list_generation)
        return;
    auto pending = m_check_requests.find(request->path_key);
    if (pending == m_check_requests.end() || pending->second != request)
        return;
    m_check_requests.erase(pending);
    auto version = m_download_state_versions.find(request->path_key);
    if ((version == m_download_state_versions.end() ? 0 : version->second) != request->state_version)
        return;
    auto digest = m_downloaded_checksums.find(request->path_key);
    if ((digest != m_downloaded_checksums.end()) != request->has_expected_digest ||
        (digest != m_downloaded_checksums.end() && digest->second != request->expected_digest))
        return;
    const std::optional<size_t> index = ResolveFile(request->identity);
    if (!index)
        return;
    File &file = m_file_list[*index];
    if (file.is_dir || file.download)
        return;
    bool changed = false;
    if (valid) {
        if (!file.IsDownload() || file.local_path != request->local_path) {
            file.flags |= FF_DOWNLOAD;
            file.local_path = request->local_path;
            changed = true;
        }
    } else if ((file.flags & FF_DOWNLOAD) != 0 || !file.local_path.empty()) {
        file.flags &= ~FF_DOWNLOAD;
        file.local_path.clear();
        changed = true;
    }
    if (changed) {
        BumpDownloadState(request->path_key);
        SendChangedEvent(EVT_DOWNLOAD, *index, valid ? request->local_path : std::string(), 0);
    }
    if (request->done)
        request->done(valid ? std::optional<std::string>(request->local_path) : std::nullopt);
}

void PrinterFileSystem::DownloadCheckFiles(std::string const &path)
{
    for (size_t i = 0; i < m_file_list.size(); ++i) {
        File const &file = m_file_list[i];
        if (((file.flags & FF_DOWNLOAD) != 0 && file.download) || file.is_dir)
            continue;
        const std::string local_path = (boost::filesystem::path(path) / safe_download_filename(file.name)).string();
        StartCheck(MakeFileIdentity(file), local_path, {});
    }
}

void PrinterFileSystem::DownloadCheckFile(size_t index, std::function<void(std::optional<std::string>)> done)
{
    if (index >= m_file_list.size() || index >= GetCount()) {
        if (done)
            done(std::nullopt);
        return;
    }
    File const &file = GetFile(index);
    if ((file.flags & FF_DOWNLOAD) == 0 || file.local_path.empty()) {
        if (done)
            done(std::nullopt);
        return;
    }
    StartCheck(MakeFileIdentity(file), file.local_path, std::move(done));
}

void PrinterFileSystem::DownloadCancel(size_t index)
{
    if (index == (size_t) -1) return;
    if (index >= m_file_list.size()) return;
    auto &file = m_file_list[index];
    if ((file.flags & FF_DOWNLOAD) == 0 || !file.download) return;
    auto activity = m_download_activity;
    if (activity && activity->download == file.download) {
        activity->cancelled.store(true);
        if (!activity->finished.exchange(true)) {
            auto weak = weak_from_this();
            if (auto self = weak.lock()) {
                self->PostCallback([weak, activity]() {
                    if (auto fs = weak.lock())
                        fs->CompleteDownload(activity, ERROR_CANCEL, {}, {});
                });
            }
        }
        return;
    }
    file.flags &= ~FF_DOWNLOAD;
    file.download.reset();
    if (!file.local_path.empty())
        CancelPendingCheck(download_path_key(file.local_path));
}

bool PrinterFileSystem::FetchModel(size_t index, std::function<void(int, std::string const &)> callback)
{
    if (m_task_flags & FF_FETCH_MODEL)
        return false;
    if (index == (size_t) -1) return false;
    if (index >= m_file_list.size()) return false;
    auto activity = std::make_shared<FetchModelActivity>();
    activity->attach_generation = m_attach_generation;
    activity->callback = std::move(callback);
    m_task_flags |= FF_FETCH_MODEL;
    m_fetch_activity = activity;
    const File &file = m_file_list[index];
    const std::string path = file.path;
    const std::string name = file.name;
    const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
    const PrinterFileIdentifier identifier = make_file_identifier(file.path, file.name, kind);
    const boost::uint64_t file_size = file.size;
    auto weak = weak_from_this();
    auto post_complete = [weak, activity](int result, std::string data) {
        if (activity->finished.exchange(true))
            return;
        if (auto self = weak.lock()) {
            self->PostCallback([weak, activity, result, data = std::move(data)]() mutable {
                if (auto fs = weak.lock())
                    fs->CompleteFetchModel(activity, result, data);
            });
        }
    };
    if (!m_connection_ready || !m_operations) {
        post_complete(ERROR_PIPE, {});
        if (!m_stopped)
            Retry();
        return true;
    }
    std::shared_ptr<IPrinterFileOperations> agent = m_operations;
    if (m_storage_capabilities.stored_print == StoredPrintMode::ModelArchive) {
        const KnownFile known = LookupKnown(path, name, kind);
        PrinterModelArchiveRequest request;
        request.dev_id = m_dev_id;
        request.root   = known.root;
        request.file   = identifier;
        request.size   = known.size ? known.size : file_size;
        const auto weak_fs = weak_from_this();
        const std::weak_ptr<FetchModelActivity> weak_activity = activity;
        const Once once = make_once();
        auto finish = [weak_fs, weak_activity, request, once](int raw_result, std::string archive) {
            if (once->exchange(true))
                return;
            if (auto locked = weak_fs.lock()) {
                auto act = weak_activity.lock();
                if (!act)
                    return;
                if (act->finished.load())
                    return;
                locked->PostCallback([weak_fs, weak_activity, request, raw_result, archive = std::move(archive)]() mutable {
                    if (auto self = weak_fs.lock()) {
                        if (auto current = weak_activity.lock())
                            self->ApplyFetchArchiveResult(current, request, raw_result, archive);
                    }
                });
            }
        };
        std::weak_ptr<FetchModelActivity> weak_cancelled = activity;
        PrinterFileCancelledFn cancelled = [weak_cancelled]() {
            auto current = weak_cancelled.lock();
            return !current || current->finished.load();
        };
        const int sent = agent->fetch_printer_model_archive(request, cancelled,
            [finish](int result, std::string archive) mutable { finish(result, std::move(archive)); });
        if (sent != 0)
            finish(sent, {});
        return true;
    }
    auto once = make_once();
    auto metadata_complete = [once, post_complete](int result, PrinterFileMetadata meta) mutable {
        if (once->exchange(true))
            return;
        std::string data;
        if (result == 0)
            data = nlohmann::json{{"estimated_time", meta.estimated_time}, {"filament_weight", meta.filament_weight}}.dump();
        post_complete(SUCCESS, std::move(data));
    };
    const int sent = agent->get_printer_file_metadata(m_dev_id, path, metadata_complete);
    if (sent != 0 && !once->exchange(true))
        post_complete(SUCCESS, {});
    return true;
}

void PrinterFileSystem::ApplyFetchArchiveResult(std::shared_ptr<FetchModelActivity> const &activity,
                                                PrinterModelArchiveRequest const &request, int result,
                                                std::string const &archive)
{
    if (!activity || m_fetch_activity != activity)
        return;
    if (activity->attach_generation != m_attach_generation || m_quit || activity->finished.load())
        return;
    const PrinterFileError cause = Slic3r::classify_printer_file_error(result);
    if (cause == Slic3r::PrinterFileError::None) {
        activity->finished.store(true);
        CompleteFetchModel(activity, SUCCESS, archive);
        return;
    }
    if (cause == Slic3r::PrinterFileError::Unsupported) {
        StartFetchArchiveFallback(activity, request);
        return;
    }
    int mapped = ERROR_PIPE;
    switch (cause) {
    case Slic3r::PrinterFileError::UpdateRequired:
        mapped = PRINTER_UPDATE_REQUIRED;
        break;
    case Slic3r::PrinterFileError::NotFound:
        mapped = FILE_NO_EXIST;
        break;
    case Slic3r::PrinterFileError::InvalidReply:
        mapped = ERROR_JSON;
        break;
    case Slic3r::PrinterFileError::Cancelled:
        mapped = ERROR_CANCEL;
        break;
    case Slic3r::PrinterFileError::Connection:
    case Slic3r::PrinterFileError::Other:
    case Slic3r::PrinterFileError::None:
    case Slic3r::PrinterFileError::Unsupported:
    default:
        mapped = ERROR_PIPE;
        break;
    }
    activity->finished.store(true);
    CompleteFetchModel(activity, mapped, {});
}

void PrinterFileSystem::StartFetchArchiveFallback(std::shared_ptr<FetchModelActivity> const &activity,
                                                  PrinterModelArchiveRequest const &request)
{
    if (!activity || m_fetch_activity != activity)
        return;
    if (activity->attach_generation != m_attach_generation || m_quit || activity->finished.load())
        return;
    if (!m_operations) {
        activity->finished.store(true);
        CompleteFetchModel(activity, ERROR_PIPE, {});
        return;
    }
    std::shared_ptr<IPrinterFileOperations> agent = m_operations;
    auto bytes = std::make_shared<std::string>();
    const Once once = make_once();
    const auto weak_fs = weak_from_this();
    const std::weak_ptr<FetchModelActivity> weak_activity = activity;
    auto finish = [weak_fs, weak_activity, once](int raw_result, std::string const &data) {
        if (once->exchange(true))
            return;
        int mapped = ERROR_PIPE;
        switch (Slic3r::classify_printer_file_error(raw_result)) {
        case Slic3r::PrinterFileError::None:
            mapped = SUCCESS;
            break;
        case Slic3r::PrinterFileError::UpdateRequired:
            mapped = PRINTER_UPDATE_REQUIRED;
            break;
        default:
            mapped = ERROR_PIPE;
            break;
        }
        if (auto locked = weak_fs.lock()) {
            locked->PostCallback([weak_fs, weak_activity, mapped, data]() {
                if (auto self = weak_fs.lock()) {
                    if (auto current = weak_activity.lock()) {
                        if (self->m_fetch_activity != current || current->attach_generation != self->m_attach_generation ||
                            self->m_quit || current->finished.load())
                            return;
                        current->finished.store(true);
                        self->CompleteFetchModel(current, mapped, mapped == SUCCESS ? data : std::string());
                    }
                }
            });
        }
    };
    auto chunk = [activity, bytes](std::uint64_t, std::string range) -> bool {
        if (activity->finished.load())
            return false;
        if (!range.empty())
            bytes->append(range);
        return true;
    };
    const int sent = agent->read_printer_file(request.dev_id, request.root, request.file, request.size, chunk,
        [finish, bytes](int result) mutable { finish(result, *bytes); });
    if (sent != 0)
        finish(sent, {});
}

void PrinterFileSystem::FetchModelCancel()
{
    if ((m_task_flags & FF_FETCH_MODEL) == 0) return;
    auto activity = m_fetch_activity;
    if (!activity)
        return;
    if (activity->finished.exchange(true))
        return;
    auto weak = weak_from_this();
    if (auto self = weak.lock()) {
        self->PostCallback([weak, activity]() {
            if (auto fs = weak.lock())
                fs->CompleteFetchModel(activity, ERROR_CANCEL, {});
        });
    }
}

void PrinterFileSystem::CompleteFetchModel(std::shared_ptr<FetchModelActivity> const &activity, int result, std::string const &data_in)
{
    if (!activity || m_fetch_activity != activity)
        return;
    if (activity->attach_generation != m_attach_generation || m_quit)
        return;
    m_fetch_activity.reset();
    m_task_flags &= ~FF_FETCH_MODEL;
    std::string data = data_in;
    if (result != 0) {
        auto iter = error_messages.find(result);
        if (iter != error_messages.end())
            data = _u8L(iter->second.c_str());
        else
            data.clear();
    }
    if (activity && activity->callback)
        activity->callback(result, data);
}

size_t PrinterFileSystem::GetCount() const
{
    if (m_group_mode == G_NONE)
        return m_file_list.size();
    return m_group_mode == G_YEAR ? m_group_year.size() : m_group_month.size();
}

int PrinterFileSystem::File::DownloadProgress() const { return download ? download->progress : !local_path.empty() ? 100 : -2; }

std::string PrinterFileSystem::File::Title() const { return Metadata("Title", ""); }

bool PrinterFileSystem::IsOpcpPrintableName(std::string const &name)
{
    return boost::algorithm::iends_with(name, ".gcode") || boost::algorithm::iends_with(name, ".gcode.3mf");
}

PrinterFileSystem::StoredPrintPlan PrinterFileSystem::PrintPlan(File const &file) const
{
    StoredPrintPlan plan;
    if (file.is_dir || m_storage_capabilities.stored_print == StoredPrintMode::NoPrint || !IsPrintable(file))
        return plan;
    const bool project = boost::algorithm::iends_with(file.name, ".gcode.3mf");
    switch (m_storage_capabilities.stored_print) {
    case StoredPrintMode::StoredPath:
        if (project) {
            if (!m_storage_capabilities.files.metadata)
                return plan;
            plan.mode                 = StoredPrintMode::StoredPath;
            plan.needs_plate_metadata = true;
        } else {
            plan.mode = StoredPrintMode::StoredPath;
        }
        return plan;
    case StoredPrintMode::ModelArchive:
        if (!m_storage_capabilities.files.read)
            return plan;
        plan.mode = StoredPrintMode::ModelArchive;
        return plan;
    case StoredPrintMode::NoPrint:
    default:
        return plan;
    }
}

std::string PrinterFileSystem::File::Metadata(std::string const &key, std::string const &dflt) const
{
    auto iter = metadata.find(key);
    return iter == metadata.end() || iter->second.empty() ? dflt : iter->second;
}

size_t PrinterFileSystem::GetIndexAtTime(boost::uint32_t time)
{
    auto   iter = std::upper_bound(m_file_list.begin(), m_file_list.end(), File{"", "", time});
    size_t n = std::distance(m_file_list.begin(), iter) - 1;
    if (m_group_mode == G_NONE) {
        return n;
    }
    auto & group = m_group_mode == G_YEAR ? m_group_year : m_group_month;
    auto iter2 = std::upper_bound(group.begin(), group.end(), n);
    return std::distance(group.begin(), iter2) - 1;
}

void PrinterFileSystem::ToggleSelect(size_t index)
{
    if (m_group_mode != G_NONE) {
        size_t beg = m_group_mode == G_YEAR ? m_group_month[m_group_year[index]] : m_group_month[index];
        size_t end_month = m_group_mode == G_YEAR ? ((index + 1) < m_group_year.size() ? m_group_year[index + 1] : m_group_month.size()) : index + 1;
        size_t end       = end_month < m_group_month.size() ? m_group_month[end_month] : m_file_list.size();
        if ((m_group_flags[index] & FF_SELECT) == 0) {
            for (int i = beg; i < end; ++i) {
                if ((m_file_list[i].flags & FF_SELECT) == 0) {
                    m_file_list[i].flags |= FF_SELECT;
                    ++m_select_count;
                }
            }
            m_group_flags[index] |= FF_SELECT;
        } else {
            for (int i = beg; i < end; ++i) {
                if (m_file_list[i].flags & FF_SELECT) {
                    m_file_list[i].flags &= ~FF_SELECT;
                    --m_select_count;
                }
            }
            m_group_flags[index] &= ~FF_SELECT;
        }
    } else if (index < m_file_list.size()) {
        // A directory is opened, never selected for a batch delete or download.
        if (m_file_list[index].is_dir)
            return;
        m_file_list[index].flags ^= FF_SELECT;
        if (m_file_list[index].flags & FF_SELECT)
            ++m_select_count;
        else
            --m_select_count;
    }
    SendChangedEvent(EVT_SELECT_CHANGED, m_select_count);
}

void PrinterFileSystem::SelectAll(bool select)
{
    if (select) {
        m_select_count = 0;
        for (auto &f : m_file_list)
            if (!f.is_dir) {
                f.flags |= FF_SELECT;
                ++m_select_count;
            }
        for (auto &s : m_group_flags) s |= FF_SELECT;
    } else {
        for (auto &f : m_file_list) f.flags &= ~FF_SELECT;
        m_select_count = 0;
        for (auto &s : m_group_flags) s &= ~FF_SELECT;
    }
    SendChangedEvent(EVT_SELECT_CHANGED, m_select_count);
}

size_t PrinterFileSystem::GetSelectCount() const { return m_select_count; }

void PrinterFileSystem::SetFocusRange(size_t start, size_t count)
{
    m_lock_start = start;
    m_lock_end = start + count;
    if (!m_stopped && (m_task_flags & FF_THUMNAIL) == 0)
        UpdateFocusThumbnail();
}

PrinterFileSystem::File const &PrinterFileSystem::GetFile(size_t index) const
{
    if (m_group_mode == G_NONE)
        return m_file_list[index];
    if (m_group_mode == G_YEAR) index = m_group_year[index];
    return m_file_list[m_group_month[index]];
}

PrinterFileSystem::File const &PrinterFileSystem::GetFile(size_t index, bool &select)
{
    if (m_group_mode == G_NONE) {
        select = m_file_list[index].IsSelect();
        return m_file_list[index];
    }
    select = m_group_flags[index] & FF_SELECT;
    if (m_group_mode == G_YEAR)
        index = m_group_year[index];
    return m_file_list[m_group_month[index]];
}

void PrinterFileSystem::SetOptions(FileSystemOptions const &options)
{
    m_options          = options;
    m_options_explicit = true;
}

PrinterFileSystem::DeviceContext PrinterFileSystem::CurrentDeviceContext() const
{
    if (m_context)
        return m_context();
    DeviceContext context;
    context.ready = true;
    return context;
}

void PrinterFileSystem::ApplyOptionsFromCapabilities()
{
    if (m_options_explicit)
        return;
    FileSystemOptions options;
    options.directories              = m_storage_capabilities.files.directories;
    options.restrict_printable_names = !m_storage_actions.allow_all_listed_models;
    options.placeholder_asset        = m_storage_actions.placeholder_asset;
    m_options = options;
}

void PrinterFileSystem::ComposeCapabilities(DeviceContext const &context)
{
    PrinterStorageCapabilities caps;
    PrinterStorageActions      actions;
    caps.ready = context.ready;
    if (m_operations) {
        const PrinterFileCapabilities files = m_operations->file_capabilities(m_dev_id);
        actions = m_operations->storage_actions(m_dev_id);
        auto offers = [&context](std::string const &command) {
            return !context.offers_command || context.offers_command(command);
        };
        caps.files           = files;
        caps.stored_print    = actions.stored_print;
        caps.model_download  = files.read && actions.allow_model_download;
        caps.history         = actions.print_history && offers("info.get_print_history");
        caps.mkdir           = files.mkdir && offers("files.mkdir");
        caps.rmdir           = files.rmdir && offers("files.rmdir");
        caps.move            = files.move && offers("files.move");
        caps.timelapse_space = actions.timelapse_space;
        caps.files.mkdir     = caps.mkdir;
        caps.files.rmdir     = caps.rmdir;
        caps.files.move      = caps.move;
    }
    m_storage_actions      = actions;
    m_storage_capabilities = caps;
    ApplyOptionsFromCapabilities();
}

void PrinterFileSystem::RefreshCapabilities()
{
    ComposeCapabilities(CurrentDeviceContext());
}

void PrinterFileSystem::Attach(std::string dev_id, std::shared_ptr<IPrinterFileOperations> operations, DeviceContextFn context)
{
    if (!m_dev_id.empty() || m_operations)
        Detach();
    m_dev_id     = std::move(dev_id);
    m_operations = std::move(operations);
    m_context    = std::move(context);
    ++m_attach_generation;
    m_prepare_serial    = 0;
    m_prepare_enabled   = false;
    m_prepare_in_flight = false;
    m_connection_ready  = false;
    m_waiting_enable        = false;
    m_waiting_support       = false;
    m_prepare_failure_retry_pending = false;
    m_prepare_auto_retry_used = false;
    m_connection_status.clear();
    m_quit      = false;
    m_stopped   = true;
    m_status    = Reconnecting;
    m_last_error = 0;
    ensure_placeholder_thumbnails();
    const DeviceContext context_now = CurrentDeviceContext();
    m_device_ready = context_now.ready;
    ComposeCapabilities(context_now);
}

void PrinterFileSystem::Detach()
{
    Stop(true);
    ++m_attach_generation;
    if (m_operations && !m_dev_id.empty())
        m_operations->reset_printer_file_connection(m_dev_id);
    m_operations.reset();
    m_dev_id.clear();
    m_context = {};
    m_storage_actions      = {};
    m_storage_capabilities = {};
    m_prepare_serial   = 0;
    m_prepare_enabled  = false;
    m_prepare_in_flight = false;
    m_connection_ready = false;
    m_waiting_enable        = false;
    m_waiting_support       = false;
    m_prepare_failure_retry_pending = false;
    m_prepare_auto_retry_used = false;
    m_connection_status.clear();
    m_device_ready     = false;
    m_status           = Reconnecting;
    m_last_error       = 0;
    m_known_files.clear();
    m_downloaded_checksums.clear();
    m_download_state_versions.clear();
    ++m_list_generation;
    CancelFocusPreview();
    CancelPendingChecks();
    m_retry_listing = false;
    m_file_list.clear();
    m_file_list_cache.clear();
    InvalidateFileIdentityIndex();
    m_group_year.clear();
    m_group_month.clear();
    m_group_flags.clear();
    m_select_count = 0;
    m_lock_start = m_lock_end = 0;
    m_list_truncated = false;
    m_directory.clear();
    m_task_flags = 0;
}

void PrinterFileSystem::UpdateDeviceState()
{
    if (m_dev_id.empty() && !m_operations)
        return;
    const bool was_ready = m_device_ready;
    const DeviceContext context_now = CurrentDeviceContext();
    m_device_ready = context_now.ready;
    ComposeCapabilities(context_now);
    if (m_quit || m_prepare_in_flight)
        return;
    // A failed preparation is retried once automatically; repeated readiness polling never
    // restarts a waiting/busy/remote preparation. Explicit Retry re-drives those.
    if (m_prepare_failure_retry_pending && m_device_ready && !m_connection_ready) {
        m_prepare_failure_retry_pending = false;
        m_prepare_auto_retry_used        = true;
        RetryInternal(false);
    } else if (!was_ready && m_device_ready && !m_connection_ready) {
        m_prepare_auto_retry_used       = false;
        m_prepare_failure_retry_pending = false;
        RetryInternal(false);
    }
}

void PrinterFileSystem::Start()
{
    if (!m_stopped)
        return;
    m_stopped = false;
    m_quit    = false;
    if (m_connection_ready) {
        Transition(ListSyncing);
        return;
    }
    Transition(Initializing);
    PrepareConnection();
}

void PrinterFileSystem::Retry()
{
    RetryInternal(true);
}

void PrinterFileSystem::RetryInternal(bool explicit_retry)
{
    if (m_dev_id.empty() && !m_operations)
        return;
    if (m_prepare_in_flight)
        return;
    m_stopped = false;
    m_quit    = false;
    if (m_connection_ready) {
        if (m_status == Failed) {
            m_retry_listing = true;
            Transition(ListSyncing);
            SchedulePendingListing();
        }
        return;
    }
    if (explicit_retry) {
        m_prepare_failure_retry_pending = false;
        m_prepare_auto_retry_used       = true;
    }
    Transition(Initializing);
    if (m_operations && m_prepare_serial > 0 && m_prepare_enabled) {
        // A preparation that already ran with the device ready is waiting or failed: let the
        // implementation retry it with the callbacks it kept from prepare. Only an implementation
        // that reports it did not handle the retry gets a fresh preparation.
        m_prepare_in_flight = true;
        if (m_operations->retry_printer_file_connection(m_dev_id) == PrinterFileRetry::NotHandled) {
            m_prepare_in_flight = false;
            PrepareConnection();
        }
        return;
    }
    PrepareConnection();
}

void PrinterFileSystem::Stop(bool quit)
{
    if (quit) {
        m_quit = true;
        InvalidateDeleteActivity();
        CancelFocusPreview();
        m_prepare_in_flight = false;
        ++m_prepare_serial;
        if (auto activity = m_download_activity) {
            activity->cancelled.store(true);
            activity->finished.store(true);
            {
                std::lock_guard<std::mutex> lock(activity->mutex);
                std::string close_error;
                close_temp_file(activity->download->temp, close_error);
                if (!close_error.empty())
                    wxLogWarning("PrinterFileSystem::Stop close error: %s\n", wxString::FromUTF8(close_error));
            }
            activity->remove_temp();
            m_download_activity.reset();
        }
        if (auto fetch = m_fetch_activity) {
            fetch->finished.store(true);
            fetch->callback = {};
            m_fetch_activity.reset();
        }
        m_task_flags &= ~(FF_FETCH_MODEL | FF_DOWNLOAD | FF_DELETED);
        CancelPendingChecks();
    } else if (m_stopped) {
        return;
    }
    m_stopped = true;
}

void PrinterFileSystem::Transition(Status status, long extra, std::string const &str)
{
    m_status = status;
    auto weak = weak_from_this();
    const std::uint64_t generation = m_attach_generation;
    PostCallback([weak, generation, status, extra, str]() {
        auto self = weak.lock();
        if (!self || self->m_attach_generation != generation || self->m_quit)
            return;
        self->SendChangedEvent(EVT_STATUS_CHANGED, static_cast<size_t>(status), str, extra);
    });
}

void PrinterFileSystem::PrepareConnection()
{
    if (m_quit || m_prepare_in_flight)
        return;
    if (m_dev_id.empty()) {
        m_connection_ready = false;
        Transition(Failed, 1);
        return;
    }
    const DeviceContext context_now = CurrentDeviceContext();
    m_device_ready = context_now.ready;
    ComposeCapabilities(context_now);
    if (!m_operations) {
        m_connection_ready = false;
        m_waiting_enable   = false;
        m_waiting_support  = false;
        m_connection_status = _u8L("Browsing file in storage is not supported in current firmware. Please update the printer firmware.");
        m_last_error = 0;
        Transition(Failed, 1);
        return;
    }
    const std::uint64_t generation = m_attach_generation;
    const std::uint64_t serial     = ++m_prepare_serial;
    m_prepare_enabled         = m_device_ready;
    m_prepare_failure_retry_pending = false;
    m_connection_status.clear();
    if (!m_prepare_enabled)
        m_connection_status = _u8L("Please confirm if the printer is connected.");
    auto weak = weak_from_this();
    auto done = [weak, generation, serial](auto const &info) {
        auto self = weak.lock();
        if (!self)
            return;
        const bool waiting_enable  = info.waiting_enable;
        const bool waiting_support = info.waiting_support;
        const std::string status   = info.status;
        auto apply = [weak, generation, serial, waiting_enable, waiting_support, status]() {
            if (auto fs = weak.lock())
                fs->ApplyPrepareInfo(generation, serial, waiting_enable, waiting_support, status);
        };
        if (wxIsMainThread())
            apply();
        else
            self->PostCallback(apply);
    };
    auto on_failure = [weak, generation, serial](std::string const &status) {
        auto self = weak.lock();
        if (!self)
            return;
        auto apply = [weak, generation, serial, status]() {
            if (auto fs = weak.lock())
                fs->ApplyPrepareFailure(generation, serial, status);
        };
        if (wxIsMainThread())
            apply();
        else
            self->PostCallback(apply);
    };
    m_prepare_in_flight = true;
    m_operations->prepare_printer_file_connection(m_dev_id, m_prepare_enabled, std::move(done), std::move(on_failure));
}

void PrinterFileSystem::ConnectReady()
{
    if (m_connection_ready)
        return;
    m_connection_ready      = true;
    m_waiting_enable        = false;
    m_waiting_support       = false;
    m_prepare_failure_retry_pending = false;
    m_prepare_in_flight     = false;
    m_last_error       = 0;
    ++m_list_generation;
    CancelFocusPreview();
    CancelPendingChecks();
    Transition(Connecting);
    Transition(ListSyncing);
    SchedulePendingListing();
}

void PrinterFileSystem::ApplyPrepareInfo(std::uint64_t generation, std::uint64_t serial, bool waiting_enable, bool waiting_support,
                                         std::string const &status)
{
    if (generation != m_attach_generation || serial != m_prepare_serial || m_quit)
        return;
    m_prepare_in_flight = false;
    m_waiting_enable  = waiting_enable;
    m_waiting_support = waiting_support;
    if (!status.empty())
        m_connection_status = status;
    else if (m_prepare_enabled)
        m_connection_status.clear();
    if (!m_prepare_enabled || m_waiting_enable || m_waiting_support || !status.empty()) {
        m_connection_ready      = false;
        m_prepare_failure_retry_pending = false;
        m_last_error            = 0;
        Transition(Failed, 1);
        return;
    }
    ConnectReady();
}

void PrinterFileSystem::ApplyPrepareFailure(std::uint64_t generation, std::uint64_t serial, std::string const &status)
{
    if (generation != m_attach_generation || serial != m_prepare_serial || m_quit)
        return;
    m_prepare_in_flight = false;
    if (!status.empty())
        m_connection_status = status;
    m_connection_ready      = false;
    m_prepare_failure_retry_pending = m_prepare_enabled && !m_prepare_auto_retry_used;
    m_last_error            = 0;
    Transition(Failed, 1);
}

void PrinterFileSystem::BuildGroups()
{
    m_group_year.clear();
    m_group_month.clear();
    if (m_file_list.empty())
        return;
    wxDateTime t = wxDateTime((time_t) m_file_list.front().time);
    m_group_year.push_back(0);
    m_group_month.push_back(0);
    for (size_t i = 0; i < m_file_list.size(); ++i) {
        wxDateTime s = wxDateTime((time_t) m_file_list[i].time);
        if (s.GetYear() != t.GetYear()) {
            m_group_year.push_back(m_group_month.size());
            m_group_month.push_back(i);
        } else if (s.GetMonth() != t.GetMonth()) {
            m_group_month.push_back(i);
        }
        t = s;
    }
}

void PrinterFileSystem::UpdateGroupSelect()
{
    m_group_flags.clear();
    int beg = 0;
    if (m_group_mode != G_NONE) {
        auto group = m_group_mode == G_YEAR ? m_group_year : m_group_month;
        if (m_group_mode == G_YEAR)
            for (auto &g : group) g = m_group_month[g];
        m_group_flags.resize(group.size(), FF_SELECT);
        for (int i = 0; i < m_file_list.size(); ++i) {
            if ((m_file_list[i].flags & FF_SELECT) == 0) {
                auto iter = std::upper_bound(group.begin(), group.end(), i);
                m_group_flags[iter - group.begin() - 1] &= ~FF_SELECT;
                if (iter == group.end()) break;
                i = *iter - 1; // start from next group
            }
        }
    }
}

PrinterFileSystem::KnownFile PrinterFileSystem::LookupKnown(std::string const &path, std::string const &name,
                                                           Slic3r::PrinterFileIdentifierKind identifier_kind) const
{
    auto it = m_known_files.find(identifier_key(path, name, identifier_kind));
    if (it != m_known_files.end())
        return it->second;
    if (!path.empty() && identifier_kind != PrinterFileIdentifierKind::Path) {
        it = m_known_files.find(path);
        if (it != m_known_files.end())
            return it->second;
    }
    if (!name.empty()) {
        it = m_known_files.find(name);
        if (it != m_known_files.end())
            return it->second;
    }
    return KnownFile{};
}

void PrinterFileSystem::InvalidateDeleteActivity()
{
    m_delete_activity.reset();
    m_task_flags &= ~FF_DELETED;
    ClearAllDeletePending();
}

void PrinterFileSystem::ClearAllDeletePending()
{
    for (File &file : m_file_list)
        file.flags &= ~FF_DELETED;
    for (auto &entry : m_file_list_cache)
        for (File &file : entry.second)
            file.flags &= ~FF_DELETED;
}

bool PrinterFileSystem::HasFileIdentity(FileIdentity const &identity) const
{
    if (identity.attach_generation != m_attach_generation)
        return false;
    auto contains = [&identity](FileList const &list) {
        for (File const &file : list)
            if (file_matches_identity(file, identity))
                return true;
        return false;
    };
    if (identity.type == m_file_type && identity.storage == m_file_storage) {
        const std::string directory = m_file_type == F_MODEL ? m_directory : std::string();
        if (identity.directory != directory)
            return false;
        return contains(m_file_list);
    }
    auto cached = m_file_list_cache.find({identity.type, identity.storage});
    return cached != m_file_list_cache.end() && contains(cached->second);
}

bool PrinterFileSystem::RemoveFileIdentity(FileIdentity const &identity)
{
    if (identity.attach_generation != m_attach_generation)
        return false;
    auto remove_from = [this, &identity](FileList &list, bool current) {
        for (std::size_t i = 0; i < list.size(); ++i) {
            if (!file_matches_identity(list[i], identity))
                continue;
            if (current) {
                FileRemoved({identity.type, identity.storage}, i, identity.identifier.value,
                            identity.identifier.kind == PrinterFileIdentifierKind::Path);
            } else {
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
            }
            m_known_files.erase(identity.identifier.value);
            return true;
        }
        return false;
    };
    if (identity.type == m_file_type && identity.storage == m_file_storage) {
        const std::string directory = m_file_type == F_MODEL ? m_directory : std::string();
        if (identity.directory != directory)
            return false;
        return remove_from(m_file_list, true);
    }
    auto cached = m_file_list_cache.find({identity.type, identity.storage});
    return cached != m_file_list_cache.end() && remove_from(cached->second, false);
}

void PrinterFileSystem::ClearFileIdentityPending(FileIdentity const &identity)
{
    if (identity.attach_generation != m_attach_generation)
        return;
    auto clear_in = [&identity](FileList &list) {
        for (File &file : list)
            if (file_matches_identity(file, identity))
                file.flags &= ~FF_DELETED;
    };
    if (identity.type == m_file_type && identity.storage == m_file_storage) {
        const std::string directory = m_file_type == F_MODEL ? m_directory : std::string();
        if (identity.directory == directory)
            clear_in(m_file_list);
        return;
    }
    auto cached = m_file_list_cache.find({identity.type, identity.storage});
    if (cached != m_file_list_cache.end())
        clear_in(cached->second);
}

void PrinterFileSystem::DeleteFilesContinue()
{
    if (m_quit || m_delete_activity)
        return;
    m_task_flags &= ~FF_DELETED;
    const PrinterFileRoot root = m_file_type == F_TIMELAPSE ? PrinterFileRoot::Timelapse : PrinterFileRoot::GCodes;
    std::vector<FileIdentity> targets;
    std::size_t name_count = 0;
    std::size_t path_count = 0;
    for (std::size_t i = 0; i < m_file_list.size(); ++i) {
        File const &file = m_file_list[i];
        if ((file.flags & FF_DELETED) == 0)
            continue;
        if (file.is_dir || file.name.empty()) {
            const_cast<File &>(file).flags &= ~FF_DELETED;
            continue;
        }
        const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
        targets.push_back(MakeFileIdentity(file));
        if (kind == PrinterFileIdentifierKind::Path)
            ++path_count;
        else
            ++name_count;
        if (name_count >= 64 || path_count >= 64)
            break;
    }
    if (targets.empty())
        return;
    if (!m_connection_ready || !m_operations || !m_storage_capabilities.files.remove) {
        ClearAllDeletePending();
        BuildGroups();
        UpdateGroupSelect();
        m_select_count = 0;
        for (File const &file : m_file_list)
            if ((file.flags & FF_SELECT) != 0)
                ++m_select_count;
        SendChangedEvent(EVT_FILE_CHANGED);
        if (!m_stopped && (!m_connection_ready || !m_operations))
            Retry();
        return;
    }
    auto activity = std::make_shared<DeleteActivity>();
    activity->attach_generation = m_attach_generation;
    activity->batch            = targets.size() > 1 && m_operations->supports_files_batch(m_dev_id);
    if (activity->batch) {
        for (FileIdentity const &identity : targets) {
            const PrinterFileIdentifierKind kind = identity.identifier.kind;
            auto group = std::find_if(activity->groups.begin(), activity->groups.end(), [&](DeleteActivity::Group const &g) {
                return g.root == root && g.kind == kind;
            });
            if (group == activity->groups.end()) {
                DeleteActivity::Group created;
                created.root = root;
                created.kind = kind;
                activity->groups.push_back(std::move(created));
                group = activity->groups.end() - 1;
            }
            DeleteActivity::Target target;
            target.identity = identity;
            group->targets.push_back(std::move(target));
        }
    } else {
        for (FileIdentity const &identity : targets) {
            DeleteActivity::Group group;
            group.root = root;
            group.kind = identity.identifier.kind;
            DeleteActivity::Target target;
            target.identity = identity;
            group.targets.push_back(std::move(target));
            activity->groups.push_back(std::move(group));
        }
    }
    m_task_flags |= FF_DELETED;
    m_delete_activity = activity;
    DispatchDeleteGroup(activity, 0);
}

void PrinterFileSystem::DispatchDeleteGroup(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index)
{
    if (!activity || m_delete_activity != activity)
        return;
    if (group_index >= activity->groups.size()) {
        m_delete_activity.reset();
        m_task_flags &= ~FF_DELETED;
        DeleteFilesContinue();
        return;
    }
    if (activity->attach_generation != m_attach_generation || m_quit || !m_operations ||
        !m_storage_capabilities.files.remove || !m_connection_ready) {
        AbandonDeleteActivity(activity);
        return;
    }
    DeleteActivity::Group &group = activity->groups[group_index];
    std::vector<PrinterFileIdentifier> identifiers;
    for (std::size_t i = 0; i < group.targets.size(); ++i) {
        DeleteActivity::Target &target = group.targets[i];
        if (target.resolved)
            continue;
        if (!HasFileIdentity(target.identity)) {
            target.resolved = true;
            target.success  = false;
            ClearFileIdentityPending(target.identity);
            continue;
        }
        identifiers.push_back(target.identity.identifier);
    }
    if (identifiers.empty()) {
        auto weak = weak_from_this();
        std::weak_ptr<DeleteActivity> pending = activity;
        PostCallback([weak, pending, group_index]() {
            if (auto fs = weak.lock())
                if (auto current = pending.lock())
                    fs->FinishDeleteGroup(current, group_index,
                                          std::vector<bool>(current->groups[group_index].targets.size(), false));
        });
        return;
    }
    if (!activity->batch && identifiers.size() != 1) {
        AbandonDeleteActivity(activity);
        return;
    }
    std::shared_ptr<IPrinterFileOperations> agent = m_operations;
    const std::string dev_id = m_dev_id;
    const auto weak_fs = weak_from_this();
    const std::weak_ptr<DeleteActivity> weak_activity = activity;
    const Once once = make_once();
    if (activity->batch) {
        auto finish = [weak_fs, weak_activity, group_index, once](PrinterFileDeleteOutcome const &outcome) {
            if (once->exchange(true))
                return;
            if (auto locked = weak_fs.lock()) {
                locked->PostCallback([weak_fs, weak_activity, group_index, outcome]() mutable {
                    if (auto self = weak_fs.lock()) {
                        if (auto act = weak_activity.lock())
                            self->ApplyDeleteGroupOutcome(act, group_index, outcome);
                    }
                });
            }
        };
        const int sent = agent->delete_printer_files(dev_id, group.root, identifiers,
            [finish](PrinterFileDeleteOutcome const &outcome) { finish(outcome); });
        if (sent != 0) {
            PrinterFileDeleteOutcome outcome;
            outcome.answered = false;
            outcome.result   = sent;
            finish(outcome);
        }
        return;
    }
    const PrinterFileIdentifier identifier = identifiers.front();
    auto finish = [weak_fs, weak_activity, group_index, once](int result) {
        if (once->exchange(true))
            return;
        if (auto locked = weak_fs.lock()) {
            locked->PostCallback([weak_fs, weak_activity, group_index, result]() {
                if (auto self = weak_fs.lock()) {
                    if (auto act = weak_activity.lock())
                        self->ApplyDeleteSingleResult(act, group_index, result);
                }
            });
        }
    };
    const int sent = agent->delete_printer_file(dev_id, group.root, identifier,
        [finish](int result) { finish(result); });
    if (sent != 0)
        finish(sent);
}

void PrinterFileSystem::ApplyDeleteGroupOutcome(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index,
                                                PrinterFileDeleteOutcome const &outcome)
{
    if (!activity || m_delete_activity != activity || group_index >= activity->groups.size())
        return;
    if (Slic3r::classify_printer_file_error(outcome.result) == PrinterFileError::Cancelled) {
        AbandonDeleteActivity(activity);
        return;
    }
    DeleteActivity::Group &group = activity->groups[group_index];
    std::vector<bool> results(group.targets.size(), false);
    for (std::size_t i = 0; i < group.targets.size(); ++i) {
        DeleteActivity::Target &target = group.targets[i];
        if (target.resolved) {
            results[i] = target.success;
            continue;
        }
        bool success = false;
        if (outcome.answered) {
            if (!outcome.failed.empty()) {
                const std::string &value = target.identity.identifier.value;
                success = std::find(outcome.failed.begin(), outcome.failed.end(), value) == outcome.failed.end();
            } else if (outcome.result == 0) {
                success = true;
            }
        }
        target.resolved = true;
        target.success  = success;
        results[i]      = success;
    }
    FinishDeleteGroup(activity, group_index, results);
}

void PrinterFileSystem::ApplyDeleteSingleResult(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index,
                                                int result)
{
    if (!activity || m_delete_activity != activity || group_index >= activity->groups.size())
        return;
    if (Slic3r::classify_printer_file_error(result) == PrinterFileError::Cancelled) {
        AbandonDeleteActivity(activity);
        return;
    }
    DeleteActivity::Group &group = activity->groups[group_index];
    std::vector<bool> results(group.targets.size(), false);
    for (std::size_t i = 0; i < group.targets.size(); ++i) {
        DeleteActivity::Target &target = group.targets[i];
        if (target.resolved) {
            results[i] = target.success;
            continue;
        }
        target.resolved = true;
        target.success  = result == 0;
        results[i]      = target.success;
    }
    FinishDeleteGroup(activity, group_index, results);
}

void PrinterFileSystem::FinishDeleteGroup(std::shared_ptr<DeleteActivity> const &activity, std::size_t group_index,
                                          std::vector<bool> const &success)
{
    if (!activity || m_delete_activity != activity || group_index >= activity->groups.size())
        return;
    if (activity->attach_generation != m_attach_generation || m_quit || !m_operations ||
        !m_storage_capabilities.files.remove) {
        AbandonDeleteActivity(activity);
        return;
    }
    DeleteActivity::Group &group = activity->groups[group_index];
    bool changed = false;
    for (std::size_t i = 0; i < group.targets.size(); ++i) {
        const bool ok = i < success.size() && success[i];
        if (ok) {
            if (RemoveFileIdentity(group.targets[i].identity))
                changed = true;
        } else {
            ClearFileIdentityPending(group.targets[i].identity);
            changed = true;
        }
    }
    if (changed) {
        BuildGroups();
        UpdateGroupSelect();
        m_select_count = 0;
        for (File const &file : m_file_list)
            if ((file.flags & FF_SELECT) != 0)
                ++m_select_count;
        SendChangedEvent(EVT_FILE_CHANGED);
    }
    ++activity->next;
    if (activity->next < activity->groups.size()) {
        DispatchDeleteGroup(activity, activity->next);
        return;
    }
    m_delete_activity.reset();
    m_task_flags &= ~FF_DELETED;
    DeleteFilesContinue();
}

void PrinterFileSystem::AbandonDeleteActivity(std::shared_ptr<DeleteActivity> const &activity)
{
    if (!activity || m_delete_activity != activity)
        return;
    ClearAllDeletePending();
    m_delete_activity.reset();
    m_task_flags &= ~FF_DELETED;
    BuildGroups();
    UpdateGroupSelect();
    m_select_count = 0;
    for (File const &file : m_file_list)
        if ((file.flags & FF_SELECT) != 0)
            ++m_select_count;
    SendChangedEvent(EVT_FILE_CHANGED);
    if (!m_stopped && (!m_connection_ready || !m_operations))
        Retry();
}

void PrinterFileSystem::DownloadNextFile()
{
    size_t index = size_t(-1);
    for (size_t i = 0; i < m_file_list.size(); ++i) {
        if (m_file_list[i].IsDownload() && m_file_list[i].DownloadProgress() == -1) {
            index = i;
            break;
        }
    }
    m_task_flags &= ~FF_DOWNLOAD;
    if (index >= m_file_list.size())
        return;
    auto &file = m_file_list[index];
    if (!file.download)
        return;
    const PrinterFileIdentifierKind kind = normalized_identifier_kind(file.path, file.name, file.identifier_kind);
    const KnownFile known = LookupKnown(file.path, file.name, kind);
    const PrinterFileIdentifier identifier = make_file_identifier(file.path, file.name, kind);
    const boost::uint64_t expected_size = known.size ? known.size : file.size;
    SendChangedEvent(EVT_DOWNLOAD, index, file.name);
    std::shared_ptr<Download> download = file.download;
    download->index = index;
    download->name  = file.name;
    download->path  = file.path;
    auto activity = std::make_shared<DownloadActivity>();
    activity->download      = download;
    activity->list_type     = std::make_pair(m_file_type, m_file_storage);
    activity->expected_size = expected_size;
    m_task_flags |= FF_DOWNLOAD;
    CancelPendingCheck(download_path_key(download->local_path));
    m_download_activity = activity;
    auto weak = weak_from_this();
    auto post_complete = [weak, activity](int result, std::string local_path, std::string error) {
        if (activity->finished.exchange(true))
            return;
        if (auto self = weak.lock()) {
            self->PostCallback([weak, activity, result, local_path = std::move(local_path), error = std::move(error)]() mutable {
                if (auto fs = weak.lock())
                    fs->CompleteDownload(activity, result, local_path, error);
            });
        }
    };
    if (!m_connection_ready || !m_operations) {
        post_complete(ERROR_PIPE, {}, {});
        if (!m_stopped)
            Retry();
        return;
    }
    std::string    temp_path, temp_error;
    TempFileHandle temp_handle;
    if (!create_unique_temp_file(download->local_path, temp_path, temp_handle, temp_error)) {
        post_complete(FILE_OPEN_ERR, {}, temp_error);
        return;
    }
    download->temp = std::move(temp_handle);
    activity->temp_path = temp_path;
    auto chunk = [weak, activity, temp_path](std::uint64_t offset, std::string bytes) -> bool {
        if (activity->cancelled.load() || activity->finished.load())
            return false;
        if (bytes.empty())
            return true;
        const boost::uint64_t expected_offset = activity->received.load();
        if (offset != expected_offset) {
            std::lock_guard<std::mutex> lock(activity->mutex);
            activity->error = std::string();
            activity->io_error.store(FILE_SIZE_ERR);
            wxLogWarning("PrinterFileSystem::DownloadNextFile offset error: %llu != %llu\n",
                         static_cast<unsigned long long>(offset), static_cast<unsigned long long>(expected_offset));
            return false;
        }
        auto &download = *activity->download;
        const std::size_t size = bytes.size();
        {
            std::lock_guard<std::mutex> lock(activity->mutex);
            std::string write_error;
            if (!write_temp_file(download.temp, bytes.data(), size, write_error)) {
                activity->error = write_error;
                activity->io_error.store(FILE_READ_WRITE_ERR);
                wxLogWarning("PrinterFileSystem::DownloadNextFile write error: %s\n", wxString::FromUTF8(write_error));
                return false;
            }
        }
        download.boost_md5.process_bytes(bytes.data(), size);
        const boost::uint64_t received = offset + size;
        activity->received.store(received);
        const int progress = activity->expected_size ? int(received * 100 / activity->expected_size) : 0;
        if (auto self = weak.lock()) {
            self->PostCallback([weak, activity, progress]() {
                if (auto fs = weak.lock()) {
                    if (fs->m_download_activity != activity || activity->finished.load() || activity->cancelled.load())
                        return;
                    auto &dl = *activity->download;
                    if (dl.progress == progress)
                        return;
                    dl.progress = progress;
                    auto file_index = fs->FindFile(activity->list_type, dl.index, dl.path.empty() ? dl.name : dl.path, !dl.path.empty());
                    dl.index = file_index.second;
                    if (dl.index != size_t(-1) && file_index.first[dl.index].download == activity->download &&
                        &file_index.first == &fs->m_file_list)
                        fs->SendChangedEvent(EVT_DOWNLOAD, dl.index, {}, CONTINUE);
                }
            });
        }
        return true;
    };
    auto finish_read = [activity, post_complete, temp_path](int raw_result) {
        if (activity->finished.load())
            return;
        int result = raw_result == 0                       ? 0
                     : raw_result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED ? PRINTER_UPDATE_REQUIRED
                     : Slic3r::classify_printer_file_error(raw_result) == PrinterFileError::Checksum ? FILE_CHECK_ERR
                     : raw_result == FILE_CHECK_ERR     ? FILE_CHECK_ERR
                     : raw_result == MD5_COMPARE_ERR    ? MD5_COMPARE_ERR
                                                        : PrinterFileSystem::listing_error(raw_result);
        const int io_error = activity->io_error.load();
        if (io_error != 0)
            result = io_error;
        std::string error;
        {
            std::lock_guard<std::mutex> lock(activity->mutex);
            error = activity->error;
        }
        auto &download = *activity->download;
        auto close_download_temp = [activity, &download](std::string &close_error) {
            std::lock_guard<std::mutex> lock(activity->mutex);
            return close_temp_file(download.temp, close_error);
        };
        if (result == 0) {
            std::string sync_error;
            bool        synced = false;
            {
                std::lock_guard<std::mutex> lock(activity->mutex);
                synced = sync_temp_file(download.temp, sync_error);
            }
            if (!synced) {
                error = sync_error;
                result = FILE_READ_WRITE_ERR;
            }
        }
        if (result == 0 && activity->received.load() != activity->expected_size) {
            wxLogWarning("PrinterFileSystem::DownloadNextFile data error: %llu != %llu\n",
                         static_cast<unsigned long long>(activity->received.load()),
                         static_cast<unsigned long long>(activity->expected_size));
            result = FILE_SIZE_ERR;
        }
        if (result == 0 && activity->finished.load()) {
            std::string close_error;
            close_download_temp(close_error);
            activity->remove_temp();
            return;
        }
        if (result == 0)
            activity->checksum = boost_md5_hex(download.boost_md5);
        if (result == 0 && activity->finished.load()) {
            std::string close_error;
            close_download_temp(close_error);
            activity->remove_temp();
            return;
        }
        if (result == 0) {
            std::string rename_error;
            bool        renamed = false;
            {
                std::lock_guard<std::mutex> lock(activity->mutex);
                renamed = replace_file_safely(download.temp, temp_path, download.local_path, rename_error);
                if (renamed)
                    activity->published.store(true);
            }
            if (!renamed) {
                error = rename_error;
                wxLogWarning("PrinterFileSystem::DownloadNextFile rename error: %s\n", wxString::FromUTF8(error));
                result = FILE_RENAME_ERR;
            } else {
                std::string close_error;
                if (!close_download_temp(close_error)) {
                    wxLogWarning("PrinterFileSystem::DownloadNextFile close error: %s\n", wxString::FromUTF8(close_error));
                    if (error.empty())
                        error = close_error;
                }
            }
        }
        if (result != 0) {
            std::string close_error;
            if (!close_download_temp(close_error) && error.empty())
                error = close_error;
            activity->remove_temp();
        }
        std::string local_path = result == SUCCESS ? download.local_path : std::string();
        post_complete(result, std::move(local_path), error);
    };
    auto done = [activity, finish_read](int result) {
        if (activity->done_once.exchange(true))
            return;
        finish_read(result);
    };
    std::shared_ptr<IPrinterFileOperations> agent = m_operations;
    const int sent = agent->read_printer_file(m_dev_id, known.root, identifier, expected_size, chunk, done);
    if (sent != 0) {
        if (!activity->done_once.exchange(true))
            finish_read(sent);
    }
}

void PrinterFileSystem::CompleteDownload(std::shared_ptr<DownloadActivity> const &activity, int result,
                                         std::string const &local_path, std::string const &error)
{
    if (!activity || m_download_activity != activity)
        return;
    std::shared_ptr<Download> download = activity->download;
    const std::string         local_key = download_path_key(download->local_path);
    download->progress = result == SUCCESS ? 100 : 0;
    download->error    = error;
    if (result != SUCCESS) {
        std::string close_error;
        {
            std::lock_guard<std::mutex> lock(activity->mutex);
            close_temp_file(activity->download->temp, close_error);
        }
        if (!close_error.empty())
            wxLogWarning("PrinterFileSystem::CompleteDownload close error: %s\n", wxString::FromUTF8(close_error));
        activity->remove_temp();
    }
    auto file_index = FindFile(activity->list_type, download->index,
                               download->path.empty() ? download->name : download->path, !download->path.empty());
    download->index = file_index.second;
    if (download->index != size_t(-1) && file_index.first[download->index].download == download) {
        auto &file = file_index.first[download->index];
        if (result == SUCCESS) {
            file.download.reset();
            file.local_path = local_path;
            if (!activity->checksum.empty())
                m_downloaded_checksums[download_path_key(local_path)] = activity->checksum;
        } else if (result == ERROR_CANCEL) {
            file.download.reset();
            file.flags &= ~FF_DOWNLOAD;
        } else {
            file.download.reset();
        }
        if (&file_index.first == &m_file_list)
            SendChangedEvent(EVT_DOWNLOAD, download->index, result ? download->error : file.local_path, result);
    }
    BumpDownloadState(local_key);
    if (m_download_activity == activity)
        m_download_activity.reset();
    m_task_flags &= ~FF_DOWNLOAD;
    DownloadNextFile();
}

static std::string durationString(long duration)
{
    static boost::regex rx("^0d(0h)?");
    auto time = boost::format("%1%d%2%h%3%m") % (duration / 86400) % ((duration % 86400) / 3600) % ((duration % 3600) / 60);
    return boost::regex_replace(time.str(), rx, "");
}

void PrinterFileSystem::CancelFocusPreview()
{
    m_focus_activity.reset();
    m_task_flags &= ~FF_THUMNAIL;
}

void PrinterFileSystem::UpdateFocusThumbnail()
{
    m_task_flags &= ~FF_THUMNAIL;
    if (m_lock_start >= m_file_list.size() || m_lock_start >= m_lock_end)
        return;
    const bool wants_metadata  = m_file_type == F_MODEL && m_storage_capabilities.files.metadata;
    const bool wants_thumbnail = m_storage_capabilities.files.thumbnail;
    std::size_t start = m_lock_start;
    std::size_t end   = std::min(m_lock_end, GetCount());
    std::vector<File> selected;
    for (; start < end; ++start) {
        auto &file = GetFile(start);
        if ((file.flags & FF_THUMNAIL) != 0)
            continue;
        if (!wants_metadata && !wants_thumbnail) {
            const_cast<File &>(file).flags |= FF_THUMNAIL;
            continue;
        }
        if (wants_metadata) {
            const_cast<File &>(file).metadata.emplace("Time", "...");
            const_cast<File &>(file).metadata.emplace("Weight", "...");
        }
        selected.push_back(file);
        if (selected.size() >= 2)
            break;
    }
    if (selected.empty())
        return;
    auto runner = std::make_shared<FocusRunner>();
    runner->weak              = weak_from_this();
    runner->attach_generation = m_attach_generation;
    runner->list_generation   = m_list_generation;
    runner->file_type         = m_file_type;
    runner->file_storage      = m_file_storage;
    runner->directory         = m_file_type == F_MODEL ? m_directory : std::string();
    runner->agent             = m_operations;
    runner->dev_id            = m_dev_id;
    for (File const &source : selected) {
        FocusRunner::Item item;
        item.source = source;
        const PrinterFileIdentifierKind kind = normalized_identifier_kind(source.path, source.name, source.identifier_kind);
        item.root           = LookupKnown(source.path, source.name, kind).root;
        item.identifier     = make_file_identifier(source.path, source.name, kind);
        item.wants_metadata = wants_metadata;
        item.wants_thumbnail = wants_thumbnail;
        runner->items.push_back(std::move(item));
    }
    m_task_flags |= FF_THUMNAIL;
    m_focus_activity = runner;
    runner->start();
}

void PrinterFileSystem::ParseMetadata(File &file, Slic3r::PrinterFileMetadata const &meta)
{
    if (meta.estimated_time > 0)
        file.metadata.emplace("Time", durationString(meta.estimated_time));
    if (meta.filament_weight > 0)
        file.metadata.emplace("Weight", std::to_string(int(round(meta.filament_weight))) + 'g');
    if (!meta.title.empty())
        file.metadata.emplace("Title", meta.title);
    file.metadata.emplace("Thumbnail", meta.thumbnail);
    int plate = 1;
    for (std::string const &thumbnail : meta.plate_thumbnails)
        if (!thumbnail.empty())
            file.metadata.emplace("plate_thumbnail_" + std::to_string(plate++), thumbnail);
}

void PrinterFileSystem::MakeDirectory(std::string const &path)
{
    if (!m_storage_capabilities.mkdir || !m_operations)
        return;
    const std::string machine = m_dev_id;
    ChangeStorage("files.mkdir", [machine, path](IPrinterFileOperations &ops, PrinterFileChangeFn done) {
        return ops.make_printer_directory(machine, path, std::move(done));
    });
}

void PrinterFileSystem::RemoveDirectory(std::string const &path)
{
    if (!m_storage_capabilities.rmdir || !m_operations)
        return;
    const std::string machine = m_dev_id;
    ChangeStorage("files.rmdir", [machine, path](IPrinterFileOperations &ops, PrinterFileChangeFn done) {
        return ops.remove_printer_directory(machine, path, std::move(done));
    });
}

void PrinterFileSystem::MoveFile(std::string const &path, std::string const &to)
{
    if (!m_storage_capabilities.move || !m_operations)
        return;
    const std::string machine = m_dev_id;
    ChangeStorage("files.move", [machine, path, to](IPrinterFileOperations &ops, PrinterFileChangeFn done) {
        return ops.move_printer_file(machine, path, to, std::move(done));
    });
}

void PrinterFileSystem::ChangeStorage(std::string const &command,
                                      std::function<int(IPrinterFileOperations &, PrinterFileChangeFn)> send)
{
    auto agent = m_operations;
    if (!agent || !send)
        return;
    const std::uint64_t generation = m_attach_generation;
    const Once     once       = make_once();
    auto weak = weak_from_this();
    auto deliver = [weak, generation, command](PrinterFileChange const &change) {
        if (auto self = weak.lock()) {
            self->PostCallback([weak, generation, command, change]() {
                if (auto fs = weak.lock())
                    fs->DeliverStorageChange(generation, command, change);
            });
        }
    };
    auto handler = [once, deliver](PrinterFileChange change) {
        if (once->exchange(true))
            return;
        deliver(change);
    };
    const int sent = send(*agent, handler);
    if (sent != 0 && !once->exchange(true)) {
        PrinterFileChange change;
        change.answered = false;
        change.result   = sent;
        deliver(change);
    }
}

void PrinterFileSystem::DeliverStorageChange(std::uint64_t generation, std::string const &command, PrinterFileChange const &change)
{
    if (generation != m_attach_generation || m_quit)
        return;
    if (change.answered && change.result == 0) {
        ListAllFiles();
        return;
    }
    const DeviceContext context_now = CurrentDeviceContext();
    bool hidden = false;
    if (context_now.note_unsupported)
        hidden = context_now.note_unsupported(command, change.result, change.reason);
    if (hidden) {
        const DeviceContext after = CurrentDeviceContext();
        m_device_ready = after.ready;
        ComposeCapabilities(after);
        SendChangedEvent(EVT_FILE_CHANGED);
        return;
    }
    // A device err_code is presented once by DeviceManager's request-scoped diagnostic,
    // which carries the result and reason; no-err_code and timeout failures stay here.
    if (change.err_code != 0)
        return;
    if (context_now.notify_refused)
        context_now.notify_refused(command, change.reason);
}

std::pair<PrinterFileSystem::FileList &, size_t> PrinterFileSystem::FindFile(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path)
{
    FileList & file_list = type == std::make_pair(m_file_type, m_file_storage) ?
                               m_file_list :
                               m_file_list_cache[type];
    if (index >= file_list.size() || (by_path ? file_list[index].path : file_list[index].name) != name) {
        auto iter = std::find_if(file_list.begin(), file_list.end(),
                [name, by_path](File &f) { return (by_path ? f.path : f.name) == name; });
        if (iter == file_list.end()) return {file_list, size_t(-1)};
        index = std::distance(file_list.begin(), iter);
    }
    return {file_list, index};
}

void PrinterFileSystem::FileRemoved(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path)
{
    auto file_index = FindFile(type, index, name, by_path);
    if (file_index.second == size_t(-1))
        return;
    const size_t remove_index = file_index.second;
    if (&file_index.first == &m_file_list) {
        auto removeFromGroup = [](std::vector<size_t> &group, size_t index, size_t total) {
            for (auto iter = group.begin(); iter != group.end(); ++iter) {
                size_t index2 = size_t(-1);
                if (*iter < index) continue;
                if (*iter == index) {
                    auto iter2 = iter + 1;
                    if (index + 1 == (iter2 == group.end() ? total : *iter2)) {
                        index2 = std::distance(group.begin(), iter);
                    }
                    ++iter;
                }
                for (; iter != group.end(); ++iter) {
                    --*iter;
                }
                return index2;
            }
            return size_t(-1);
        };
        size_t index2 = removeFromGroup(m_group_month, remove_index, m_file_list.size());
        if (index2 < m_group_month.size()) {
            size_t index3 = removeFromGroup(m_group_year, index2, m_group_month.size());
            if (index3 < m_group_year.size()) {
                m_group_year.erase(m_group_year.begin() + index3);
                if (m_group_mode == G_YEAR)
                    m_group_flags.erase(m_group_flags.begin() + index3);
            }
            m_group_month.erase(m_group_month.begin() + index2);
            if (m_group_mode == G_MONTH)
                m_group_flags.erase(m_group_flags.begin() + index2);
        }
    }
    if (remove_index < file_index.first.size()) {
        file_index.first.erase(file_index.first.begin() + remove_index);
        if (&file_index.first == &m_file_list)
            InvalidateFileIdentityIndex();
    }
}

struct CallbackEvent : wxCommandEvent
{
    CallbackEvent(std::function<void(void)> const &callback, boost::weak_ptr<PrinterFileSystem> owner) : wxCommandEvent(EVT_FILE_CALLBACK), callback(callback), owner(owner) {}
    ~CallbackEvent(){ if (!owner.expired()) callback(); }
    std::function<void(void)> const callback;
    boost::weak_ptr<PrinterFileSystem> owner;
};

void PrinterFileSystem::PostCallback(std::function<void(void)> const& callback)
{
    wxCommandEvent *e = new CallbackEvent(callback, boost::weak_ptr<PrinterFileSystem>(shared_from_this()));
    wxQueueEvent(this, e);
}

void PrinterFileSystem::SendChangedEvent(wxEventType type, size_t index, std::string const &str, long extra)
{
    wxCommandEvent event(type);
    event.SetEventObject(this);
    event.SetInt(index);
    if (!str.empty())
        event.SetString(wxString::FromUTF8(str.c_str()));
    else if (auto iter = error_messages.find(extra); iter != error_messages.end())
        event.SetString(_L(iter->second.c_str()));
    else if (extra > CONTINUE && extra != ERROR_CANCEL)
        event.SetString(wxString::Format(_L("Error code: %d"), int(extra)));
    event.SetExtraLong(extra);
    if (wxThread::IsMain())
        ProcessEventLocally(event);
    else
        wxPostEvent(this, event);
}
