#include "UpdateHandoff.hpp"

#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/system/error_code.hpp>
#include <cstdint>
#include <cstdlib>
#include <algorithm>
#include <exception>
#include <ios>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>

#ifdef _WIN32
#include <boost/nowide/cstdlib.hpp>
#endif

#include <boost/filesystem.hpp>
#include <nlohmann/json.hpp>

#include "Utils.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace Slic3r {

namespace {

namespace fs = boost::filesystem;
using nlohmann::json;

std::string text_field(const json& object, const char* key)
{
    auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return std::string();
    return it->get<std::string>();
}

int64_t integer_field(const json& object, const char* key)
{
    auto it = object.find(key);
    if (it == object.end() || !it->is_number())
        return 0;
    // A number above INT64_MAX parses as unsigned and get<int64_t>() throws.
    try {
        return it->get<int64_t>();
    } catch (const std::exception&) {
        return 0;
    }
}

// Parses one of the records below. A file that is not a JSON object is treated as missing,
// which is what every caller does with a false return.
bool parse_record(const std::string& text, json& out)
{
    try {
        out = json::parse(text);
    } catch (const std::exception&) {
        return false;
    }
    return out.is_object();
}

std::string& cache_dir_override()
{
    static std::string dir;
    return dir;
}

// Empty when the caller did not name an install: downloads then share the flat directory.
std::string& install_root_override()
{
    static std::string root;
    return root;
}

// The OS cache directory, resolved without wx: the application resolves the
// cache with wx and passes it in the handoff, so this is only reached by tests and
// by a helper started without one. Nothing here may fall back to the data
// directory, which the updater is not supposed to write to.
std::string os_cache_root()
{
#ifdef _WIN32
    // nowide: a profile path such as C:\Users\José\AppData is not representable in the
    // ANSI bytes std::getenv returns, and every path the updater handles is UTF-8.
    if (const char* local = boost::nowide::getenv("LOCALAPPDATA"); local != nullptr && local[0] != '\0')
        return (fs::path(local) / "OrcaSlicer" / "updater").string();
#elif defined __APPLE__
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
        return (fs::path(home) / "Library" / "Caches" / "OrcaSlicer" / "updater").string();
#else
    if (const char* cache = std::getenv("XDG_CACHE_HOME"); cache != nullptr && cache[0] != '\0')
        return (fs::path(cache) / "OrcaSlicer" / "updater").string();
    if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0')
        return (fs::path(home) / ".cache" / "OrcaSlicer" / "updater").string();
#endif
    boost::system::error_code ec;
    const fs::path          temp = fs::temp_directory_path(ec);
    if (!ec)
        return (temp / "OrcaSlicer" / "updater").string();
    return "OrcaSlicer-updater";
}

std::string cache_root()
{
    const std::string& override_dir = cache_dir_override();
    if (!override_dir.empty())
        return override_dir;
    return os_cache_root();
}

void ensure_parent_dir(const std::string& path)
{
    const fs::path parent = fs::path(path).parent_path();
    if (parent.empty())
        return;
    boost::system::error_code ec;
    fs::create_directories(parent, ec);
}

bool read_file(const std::string& path, std::string& out)
{
    boost::nowide::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

bool write_file_atomic(const std::string& path, const std::string& payload)
{
    ensure_parent_dir(path);
    return !write_file_atomically(path, payload, /*binary=*/true);
}

void remove_file(const std::string& path)
{
    boost::system::error_code ec;
    fs::remove(path, ec);
}

bool is_plain_path_segment(const std::string& segment)
{
    if (segment.empty() || segment == "." || segment == "..")
        return false;
    return std::all_of(segment.begin(), segment.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
               c == '+' || c == '-';
    });
}

// Markers are compared without the line ending an editor or a text writer may add.
void trim_trailing_space(std::string& text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
        text.pop_back();
}

#ifdef _WIN32
using LockHandle = HANDLE;
#else
using LockHandle = int;
#endif

// The install locks this process holds, by path. A lock lives as long as its open
// handle, so the OS drops it when the holder exits, even if it crashed.
std::map<std::string, LockHandle>& held_install_locks()
{
    static std::map<std::string, LockHandle> locks;
    return locks;
}

std::mutex& held_install_locks_mutex()
{
    static std::mutex mutex;
    return mutex;
}

void close_lock_file(LockHandle handle)
{
#ifdef _WIN32
    ::CloseHandle(handle);
#else
    ::close(handle);
#endif
}

// Takes the exclusive lock without waiting. False when another handle holds the lock.
// The file stays empty: a held range lock denies reads through any other handle on
// Windows, so a pid written there could not be read while the lock is held anyway.
bool open_lock_file(const std::string& path, LockHandle& out)
{
#ifdef _WIN32
    const HANDLE handle = ::CreateFileW(boost::nowide::widen(path).c_str(), GENERIC_READ | GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    // A range beyond the end of the file is a valid lock.
    OVERLAPPED overlapped = {};
    if (!::LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlapped)) {
        ::CloseHandle(handle);
        return false;
    }
    // A file left behind by an older build still holds its owner pid; empty it.
    ::SetFilePointer(handle, 0, nullptr, FILE_BEGIN);
    ::SetEndOfFile(handle);
    out = handle;
    return true;
#else
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0)
        return false;
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return false;
    }
    // The file may have been removed between open and flock. A lock on that file excludes nobody.
    struct stat opened  = {};
    struct stat current = {};
    if (::fstat(fd, &opened) != 0 || ::stat(path.c_str(), &current) != 0 || opened.st_dev != current.st_dev ||
        opened.st_ino != current.st_ino) {
        ::close(fd);
        return false;
    }
    if (::ftruncate(fd, 0) != 0) {
        ::close(fd);
        return false;
    }
    out = fd;
    return true;
#endif
}

} // namespace

std::string updater_cache_dir()
{
    return cache_root();
}

void set_updater_cache_dir(const std::string& dir)
{
    cache_dir_override() = dir;
}

void clear_updater_cache_dir()
{
    cache_dir_override().clear();
    install_root_override().clear();
}

void set_updater_install_root(const std::string& root)
{
    install_root_override() = root;
}

std::string updater_install_root()
{
    return install_root_override();
}

std::string updater_download_dir()
{
    const fs::path base = fs::path(cache_root()) / "downloads";
    const std::string& root = install_root_override();
    if (root.empty())
        return base.string();
    return (base / install_identity_hex(root)).string();
}

std::string updater_helper_dir()
{
    const fs::path base = fs::path(cache_root()) / "helper";
    const std::string& root = install_root_override();
    if (root.empty())
        return base.string();
    return (base / install_identity_hex(root)).string();
}

std::string updater_handoff_path(const std::string& job)
{
    const std::string& root = install_root_override();
    std::string        name = "handoff";
    // Keyed like the downloads: two copies share one cache, and one must not overwrite the
    // job another one has handed to its helper.
    if (!root.empty())
        name += "-" + install_identity_hex(root);
    if (!job.empty())
        name += "-" + job;
    return (fs::path(cache_root()) / (name + ".json")).string();
}

std::string updater_install_record_path()
{
    const std::string& root = install_root_override();
    // Keyed like the downloads: a record belongs to the install the helper wrote it for, and
    // another copy sharing the cache must not consume or overwrite it before that install
    // starts and records its build.
    if (root.empty())
        return (fs::path(cache_root()) / "installed.json").string();
    return (fs::path(cache_root()) / ("installed-" + install_identity_hex(root) + ".json")).string();
}

std::string updater_pending_path()
{
    const std::string& root = install_root_override();
    // Keyed like the downloads: a swap in flight belongs to one install, and another copy
    // sharing the cache must not read, settle or delete its recovery record.
    if (root.empty())
        return (fs::path(cache_root()) / "pending.json").string();
    return (fs::path(cache_root()) / ("pending-" + install_identity_hex(root) + ".json")).string();
}

std::string updater_lock_path()
{
    return (fs::path(cache_root()) / "install.lock").string();
}

std::string updater_download_lock_path()
{
    return (fs::path(updater_download_dir()) / "download.lock").string();
}

std::string updater_log_path()
{
    return (fs::path(cache_root()) / "updater.log").string();
}

std::string updater_failure_path()
{
    const std::string& root = install_root_override();
    // Keyed like the other records: a failed download belongs to the install whose helper
    // started it, and the next start of another copy must not report or clear it.
    if (root.empty())
        return (fs::path(cache_root()) / "update_failed.txt").string();
    return (fs::path(cache_root()) / ("update_failed-" + install_identity_hex(root) + ".txt")).string();
}

bool write_update_failure(const std::string& message)
{
    return write_file_atomic(updater_failure_path(), message);
}

bool read_update_failure(std::string& message)
{
    if (read_file(updater_failure_path(), message) && !message.empty())
        return true;
    // A silent run that could not read its handoff does not know which install it belongs
    // to and leaves the flat name; the next start reports it as a failed check.
    const std::string flat = (fs::path(cache_root()) / "update_failed.txt").string();
    return flat != updater_failure_path() && read_file(flat, message) && !message.empty();
}

void remove_update_failure()
{
    remove_file(updater_failure_path());
    remove_file((fs::path(cache_root()) / "update_failed.txt").string());
}

std::string install_identity_hex(const std::string& install_root)
{
    if (install_root.empty())
        return std::string();

    std::string normalised = install_root;
    while (normalised.size() > 1 && (normalised.back() == '/' || normalised.back() == '\\'))
        normalised.pop_back();
#ifdef _WIN32
    for (char& c : normalised)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
#endif
    uint64_t hash = 14695981039346656037ull;
    for (const char c : normalised) {
        hash ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        hash *= 1099511628211ull;
    }
    static const char* const hex = "0123456789abcdef";
    std::string              result;
    for (int shift = 60; shift >= 0; shift -= 4)
        result.push_back(hex[(hash >> shift) & 0xfu]);
    return result;
}

std::string install_identity_key(const std::string& install_root)
{
    return "installed_artifact:" + install_identity_hex(install_root);
}

DownloadPaths download_paths(const std::string& dir, const std::string& asset_name)
{
    std::string name = fs::path(asset_name).filename().string();
    // "." and ".." survive filename() and would name a directory rather than a file.
    if (name == "." || name == "..")
        name.clear();
    const std::string keep = name.empty() ? std::string("update.part") : name;
    DownloadPaths     paths;
    paths.part     = (fs::path(dir) / (keep + ".part")).string();
    paths.marker   = (fs::path(dir) / (keep + ".part.digest")).string();
    paths.artifact = (fs::path(dir) / keep).string();
    paths.verified = (fs::path(dir) / (keep + ".part.verified")).string();
    return paths;
}

bool download_is_verified(const std::string& dir,
                          const std::string& asset_name,
                          const std::string& digest,
                          int64_t            expected_size)
{
    if (expected_size <= 0)
        return false;

    const DownloadPaths paths = download_paths(dir, asset_name);
    boost::system::error_code ec;
    if (!fs::is_regular_file(paths.artifact, ec))
        return false;
    const auto size = fs::file_size(paths.artifact, ec);
    if (ec || static_cast<int64_t>(size) != expected_size)
        return false;

    std::string recorded;
    if (!read_file(paths.verified, recorded))
        return false;
    trim_trailing_space(recorded);
    return recorded == digest;
}

bool mark_download_verified(const std::string& dir, const std::string& asset_name, const std::string& digest)
{
    return write_file_atomic(download_paths(dir, asset_name).verified, digest);
}

void remove_download(const std::string& dir, const std::string& asset_name)
{
    const DownloadPaths paths = download_paths(dir, asset_name);
    remove_file(paths.artifact);
    remove_file(paths.verified);
    remove_file(paths.marker);
    remove_file(paths.part);
}

DownloadPrep prepare_download_dir(const std::string& dir,
                                  const std::string& asset_name,
                                  const std::string& digest,
                                  int64_t            expected_size)
{
    DownloadPrep        prep;
    const fs::path      directory(dir);
    const DownloadPaths paths = download_paths(dir, asset_name);
    const fs::path      part(paths.part);
    const fs::path      marker(paths.marker);
    const fs::path      artifact(paths.artifact);
    const fs::path      verified(paths.verified);

    boost::system::error_code ec;
    if (!fs::is_directory(directory, ec))
        fs::create_directories(directory, ec);

    // A .part is resumed only for the build it was started for, and only while it is
    // smaller than that build: anything else is a leftover.
    std::string recorded;
    const bool  have_marker = read_file(marker.string(), recorded);
    trim_trailing_space(recorded);
    if (!digest.empty() && fs::is_regular_file(part, ec) && have_marker) {
        prep.resumable = recorded == digest;
        if (prep.resumable && expected_size > 0) {
            const auto size = fs::file_size(part, ec);
            if (!ec) {
                prep.complete  = static_cast<int64_t>(size) == expected_size;
                prep.resumable = static_cast<int64_t>(size) < expected_size;
            }
        }
    }

    // The helper renames a verified download to its asset name. It is kept while it is this
    // build's, so a prefetch that is never installed does not download the artifact again.
    if (!prep.complete && !digest.empty() && expected_size > 0 && recorded == digest) {
        const auto size = fs::file_size(artifact, ec);
        prep.complete   = !ec && static_cast<int64_t>(size) == expected_size;
    }

    // Checked before this, so the marker of a verified artifact is not taken for a leftover.
    if (!prep.resumable && !prep.complete) {
        for (const fs::path& stale : {part, marker})
            if (fs::is_regular_file(stale, ec) && fs::remove(stale, ec))
                prep.dropped.push_back(stale.string());
    }

    // Whatever else sits here is another candidate's, and stays: with a per-install directory a
    // second helper (a channel switch, a new download) may be writing it beside this download.
    // The verified marker belongs to the artifact, so the two are swept together.
    std::vector<std::string> own_names;
    if (!prep.complete) {
        own_names.push_back(artifact.filename().string());
        own_names.push_back(verified.filename().string());
        // A file that could not be read is set aside for the next run; this sweep is that run.
        own_names.push_back(artifact.filename().string() + ".unreadable");
    }
    if (asset_name.empty()) {
        // The names a download took before it was named after its asset.
        own_names.emplace_back("update.part");
        own_names.emplace_back("update.part.digest");
    }

    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path entry = it->path();
        if (!fs::is_regular_file(entry, ec))
            continue;
        if (entry == part || entry == marker)
            continue;
        const std::string name = entry.filename().string();
        if (std::find(own_names.begin(), own_names.end(), name) == own_names.end())
            continue;
        if (fs::remove(entry, ec))
            prep.dropped.push_back(entry.string());
    }

    // Recorded before the download, so a later run knows which build the .part belongs to.
    // Not while an old .part survives: the download would resume on top of it.
    if (!prep.complete && !fs::exists(part, ec))
        (void) write_file_atomic(marker.string(), digest);
    return prep;
}

void discard_download(const std::string& dir, const std::string& asset_name)
{
    const DownloadPaths paths = download_paths(dir, asset_name);
    remove_file(paths.artifact);
    remove_file(paths.verified);
    remove_file(paths.marker);
}

bool is_release_download_url(const std::string& url, const std::string& asset_name)
{
    static const std::string prefix = "https://github.com/OrcaSlicer/OrcaSlicer/releases/download/";
    if (asset_name.empty() || url.compare(0, prefix.size(), prefix) != 0)
        return false;

    // Exactly <tag>/<asset_name>: no other path segment, query, fragment or escape can
    // reach a different repository path once curl normalizes the URL.
    const std::string rest  = url.substr(prefix.size());
    const std::string::size_type slash = rest.find('/');
    if (slash == std::string::npos || rest.find('/', slash + 1) != std::string::npos)
        return false;
    const std::string tag  = rest.substr(0, slash);
    const std::string name = rest.substr(slash + 1);
    return name == asset_name && is_plain_path_segment(tag) && is_plain_path_segment(name);
}

std::string handoff_to_json(const UpdateHandoff& handoff)
{
    json j;
    j["channel"]       = handoff.channel;
    j["version"]       = handoff.version;
    j["version_label"] = handoff.version_label;
    j["asset_name"]    = handoff.asset_name;
    j["url"]           = handoff.url;
    j["digest"]        = handoff.digest;
    j["size"]          = handoff.size;
    j["flavour"]       = handoff.flavour;
    j["install_root"]  = handoff.install_root;
    j["exe_path"]      = handoff.exe_path;
    j["cache_dir"]     = handoff.cache_dir;
    j["parent_pid"]    = handoff.parent_pid;
    j["log_path"]      = handoff.log_path;
    j["lock_path"]     = handoff.lock_path;
    j["theme"]         = handoff.theme;
    return j.dump();
}

bool handoff_from_json(const std::string& text, UpdateHandoff& out)
{
    json j;
    if (!parse_record(text, j))
        return false;

    out.channel       = text_field(j, "channel");
    out.version       = text_field(j, "version");
    out.version_label = text_field(j, "version_label");
    out.asset_name    = text_field(j, "asset_name");
    out.url           = text_field(j, "url");
    out.digest        = text_field(j, "digest");
    out.size          = integer_field(j, "size");
    out.flavour       = text_field(j, "flavour");
    out.install_root  = text_field(j, "install_root");
    out.exe_path      = text_field(j, "exe_path");
    out.cache_dir     = text_field(j, "cache_dir");
    out.parent_pid    = integer_field(j, "parent_pid");
    out.log_path      = text_field(j, "log_path");
    out.lock_path     = text_field(j, "lock_path");
    out.theme         = text_field(j, "theme");
    return true;
}

bool write_handoff(const UpdateHandoff& handoff, const std::string& job)
{
    return write_file_atomic(updater_handoff_path(job), handoff_to_json(handoff));
}

bool read_handoff(UpdateHandoff& out, const std::string& job)
{
    std::string text;
    if (!read_file(updater_handoff_path(job), text))
        return false;
    return handoff_from_json(text, out);
}

void remove_handoff(const std::string& job)
{
    remove_file(updater_handoff_path(job));
}

std::string install_record_to_json(const InstallRecord& record)
{
    json j;
    j["digest"]  = record.digest;
    j["channel"] = record.channel;
    j["version"] = record.version;
    j["target"]  = record.target;
    return j.dump();
}

bool install_record_from_json(const std::string& text, InstallRecord& out)
{
    json j;
    if (!parse_record(text, j))
        return false;

    out.digest  = text_field(j, "digest");
    out.channel = text_field(j, "channel");
    out.version = text_field(j, "version");
    out.target  = text_field(j, "target");
    return true;
}

bool write_install_record(const InstallRecord& record)
{
    return write_file_atomic(updater_install_record_path(), install_record_to_json(record));
}

bool read_install_record(InstallRecord& out)
{
    std::string text;
    if (!read_file(updater_install_record_path(), text))
        return false;
    return install_record_from_json(text, out);
}

void remove_install_record()
{
    remove_file(updater_install_record_path());
}

std::string pending_install_to_json(const PendingInstall& pending)
{
    json j;
    j["backup"]  = pending.backup;
    j["target"]  = pending.target;
    j["digest"]  = pending.digest;
    j["channel"] = pending.channel;
    j["version"] = pending.version;
    return j.dump();
}

bool pending_install_from_json(const std::string& text, PendingInstall& out)
{
    json j;
    if (!parse_record(text, j))
        return false;

    out.backup  = text_field(j, "backup");
    out.target  = text_field(j, "target");
    out.digest  = text_field(j, "digest");
    out.channel = text_field(j, "channel");
    out.version = text_field(j, "version");
    return true;
}

bool write_pending_install(const PendingInstall& pending)
{
    return write_file_atomic(updater_pending_path(), pending_install_to_json(pending));
}

bool read_pending_install(PendingInstall& out)
{
    std::string text;
    if (!read_file(updater_pending_path(), text))
        return false;
    return pending_install_from_json(text, out);
}

void remove_pending_install()
{
    remove_file(updater_pending_path());
}

bool acquire_install_lock(const std::string& path)
{
    std::lock_guard<std::mutex> guard(held_install_locks_mutex());
    if (held_install_locks().count(path) != 0)
        return false;
    ensure_parent_dir(path);
    LockHandle handle{};
    if (!open_lock_file(path, handle))
        return false;
    held_install_locks().emplace(path, handle);
    return true;
}

void release_install_lock(const std::string& path)
{
    std::lock_guard<std::mutex> guard(held_install_locks_mutex());
    const auto it = held_install_locks().find(path);
    if (it == held_install_locks().end())
        return;
    // The file stays in place. Deleting it lets a waiter that opened it just before the
    // unlink lock the unlinked handle, while the next process creates and locks a new file
    // at the same name: two holders. The OS lock is the record, and an empty file holds
    // nothing, so the name is reused.
    close_lock_file(it->second);
    held_install_locks().erase(it);
}

} // namespace Slic3r
