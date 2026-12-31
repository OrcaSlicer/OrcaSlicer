#include "PrinterFileSystem.h"
#include "libslic3r/Utils.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/I18N.hpp"

#include "../BitmapCache.hpp"
#include "IPrinterFileBackend.hpp"

#include <algorithm>
#include <boost/algorithm/hex.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/date_time/posix_time/posix_time_duration.hpp>
#include <boost/date_time/posix_time/posix_time_types.hpp>
#include <boost/date_time/posix_time/posix_time_config.hpp>
#include <boost/endian/conversion.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/thread/lock_types.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/weak_ptr.hpp>
#include <boost/uuid/detail/md5.hpp>
#include <boost/regex.hpp>

#include <string>
#include <cerrno>
#include <system_error>
#include <wx/event.h>
#include <wx/image.h>
#include <map>
#include <vector>
#include <cassert>
#include <utility>
#include <ctime>
#include <openssl/md5.h>
#include <atomic>
#include <memory>
#include <wx/log.h>
#include <wx/string.h>
#include <ios>
#include <iterator>
#include <functional>
#include <wx/datetime.h>
#include <sstream>
#include <istream>
#include <optional>
#include <variant>
#include "libslic3r/Semver.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <wx/mstream.h>
#include "nlohmann/json.hpp"

#include <wx/thread.h>

#ifndef NDEBUG
//#define PRINTER_FILE_SYSTEM_TEST
#endif

static Slic3r::GUI::files::Unpack empty_body_source()
{
    return [] { return Slic3r::GUI::files::Body{std::monostate{}}; };
}

std::string last_system_error() {
    return Slic3r::decode_path(std::error_code(
#ifdef _WIN32
        GetLastError(),
#else
        errno,
#endif
        std::system_category()).message().c_str());
}

wxDEFINE_EVENT(EVT_STATUS_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_MODE_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_FILE_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_SELECT_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_THUMBNAIL, wxCommandEvent);
wxDEFINE_EVENT(EVT_DOWNLOAD, wxCommandEvent);
wxDEFINE_EVENT(EVT_MEDIA_ABILITY_CHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPLOADING, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPLOAD_CHANGED, wxCommandEvent);

wxDEFINE_EVENT(EVT_FILE_CALLBACK, wxCommandEvent);

static wxBitmap default_thumbnail;
// The picture of a file without one of its own on an OPCP printer: printer_file carries the Bambu Lab logo.
static wxBitmap neutral_thumbnail;
// The picture of a directory of an OPCP printer's model listing.
static wxBitmap folder_thumbnail;

static wxBitmap load_placeholder(std::string const &name)
{
    wxBitmap bitmap = *Slic3r::GUI::BitmapCache().load_svg(name, 0, 0);
#ifdef __APPLE__
    bitmap = wxBitmap(bitmap.ConvertToImage(), -1, 1);
#endif
    return bitmap;
}

static void ensure_placeholder_thumbnails(bool native)
{
    if (native && !default_thumbnail.IsOk())
        default_thumbnail = load_placeholder("printer_file");
    if (!neutral_thumbnail.IsOk())
        neutral_thumbnail = load_placeholder("printer_file_neutral");
    if (!folder_thumbnail.IsOk())
        folder_thumbnail = load_placeholder("printer_folder");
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

PrinterFileSystem::PrinterFileSystem()
    : PrinterFileSystem(Route::Native)
{
}

PrinterFileSystem::PrinterFileSystem(Route route)
{
    if (route == Route::Native) {
        m_native_backend = Slic3r::GUI::make_printer_file_backend();
        ensure_placeholder_thumbnails(true);
    } else if (route == Route::Agent) {
        ensure_placeholder_thumbnails(false);
    }
#ifdef PRINTER_FILE_SYSTEM_TEST
    auto time = wxDateTime::Now();
    wxString path = "D:\\work\\pic\\";
    for (int i = 0; i < 10; ++i) {
        auto name = wxString::Format(L"gcode-%02d.3mf", i + 1);
        m_file_list.push_back({name.ToUTF8().data(), "", time.GetTicks(), 26937, i < 5 ? FF_DOWNLOAD : 0, default_thumbnail});
        std::ifstream ifs((path + name).ToUTF8().data(), std::ios::binary);
        if (ifs)
            ParseThumbnail(m_file_list.back(), ifs);
        time.Add(wxDateSpan::Days(-1));
    }
    m_file_list.swap(m_file_list_cache[{F_MODEL, ""}]);
    time = wxDateTime::Now();
    for (int i = 0; i < 100; ++i) {
        auto name = wxString::Format(L"img-%03d.jpg", i + 1);
        wxImage im(path + name);
        m_file_list.push_back({name.ToUTF8().data(), "", time.GetTicks(), 26937, i < 20 ? FF_DOWNLOAD : 0, i > 3 ? im : default_thumbnail});
        time.Add(wxDateSpan::Days(-1));
    }
    m_file_list[0].thumbnail = default_thumbnail;
    m_file_list.swap(m_file_list_cache[{F_TIMELAPSE, ""}]);
#endif
}

PrinterFileSystem::~PrinterFileSystem()
{
    m_recv_thread.detach();
}

void PrinterFileSystem::SetFileType(FileType type, std::string const &storage)
{
    if (m_file_type == type && m_file_storage == storage)
        return;
    SelectAll(false);
    assert(m_file_list_cache[std::make_pair(m_file_type, m_file_storage)].empty());
    m_file_list.swap(m_file_list_cache[{m_file_type, m_file_storage}]);
    std::swap(m_file_type, type);
    m_file_storage = storage;
    m_file_list.swap(m_file_list_cache[{m_file_type, m_file_storage}]);
    m_lock_start = m_lock_end = 0;
    BuildGroups();
    UpdateGroupSelect();
    SendChangedEvent(EVT_FILE_CHANGED);
    if (type == F_INVALID_TYPE)
        return;
    if (!m_connected)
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

void PrinterFileSystem::ListAllFiles()
{
    Slic3r::GUI::files::List request;
    switch (m_file_type) {
    case F_TIMELAPSE: request.type = Slic3r::GUI::files::FileType::Timelapse; break;
    case F_VIDEO:     request.type = Slic3r::GUI::files::FileType::Video; break;
    case F_MODEL:     request.type = Slic3r::GUI::files::FileType::Model; break;
    default:          request.type = Slic3r::GUI::files::FileType::Model; break;
    }
    request.storage = m_file_storage;
    // An OPCP printer lists one directory of its models at a time.
    const std::string directory = m_opcp && m_file_type == F_MODEL ? m_directory : std::string();
    request.directory = directory;
    // Whether the printer left files out of the list, which only an OPCP printer's answer says.
    auto truncated = std::make_shared<std::atomic<bool>>(false);
    SendRequest<FileList>(Slic3r::GUI::files::Request{request}, [type = m_file_type, truncated](Slic3r::GUI::files::Body const &body, FileList & list) -> int {
        const auto& listing = std::get<Slic3r::GUI::files::Listing>(body);
        truncated->store(listing.truncated);
        for (const auto& entry : listing.files) {
            if (type > F_TIMELAPSE && entry.path.empty()) // Fix old printer that always return timelapses
                return FILE_TYPE_ERR;
            File ff   = {entry.name, entry.path, time_t(entry.modified), entry.size, 0};
            ff.is_dir = entry.is_dir;
            list.push_back(ff);
        }
        return 0;
    }, [this, type = m_file_type, truncated, directory](int result, FileList list) {
        if (result != 0) {
            m_last_error = result;
            m_status = Status::Failed;
            m_list_truncated = false;
            m_file_list.clear();
            BuildGroups();
            UpdateGroupSelect();
            SendChangedEvent(EVT_STATUS_CHANGED, m_status, "", result);
            SendChangedEvent(EVT_FILE_CHANGED);
            return 0;
        }
        // A list of another type, or of a directory left since, is stale.
        if (type != m_file_type || directory != (m_opcp && m_file_type == F_MODEL ? m_directory : std::string()))
            return 0;
        m_list_truncated = truncated->load();
        m_file_list.swap(list);
        for (auto & file : m_file_list) {
            file.thumbnail = file.is_dir ? folder_thumbnail : m_opcp ? neutral_thumbnail : default_thumbnail;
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
                if (iter1->path == iter2->path && iter1->name == iter2->name) {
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
        BuildGroups();
        UpdateGroupSelect();
        m_last_error = 0;
        m_status = Status::ListReady;
        SendChangedEvent(EVT_STATUS_CHANGED, m_status);
        SendChangedEvent(EVT_FILE_CHANGED);
        if ((m_task_flags & FF_DOWNLOAD) == 0)
            DownloadNextFile();
        return 0;
    });
}

void PrinterFileSystem::EnterDirectory(std::string const &path)
{
    if (m_directory == path)
        return;
    m_directory = path;
    SelectAll(false);
    m_file_list.clear();
    m_list_truncated = false;
    m_lock_start = m_lock_end = 0;
    BuildGroups();
    UpdateGroupSelect();
    SendChangedEvent(EVT_FILE_CHANGED);
    if (!m_connected || m_file_type != F_MODEL)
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

void PrinterFileSystem::DeleteFiles(size_t index)
{
    if (index == size_t(-1)) {
        size_t n = 0;
        for (size_t i = 0; i < m_file_list.size(); ++i) {
            auto &file = m_file_list[i];
            if ((file.flags & FF_SELECT) != 0 && (file.flags & FF_DELETED) == 0) {
                file.flags |= FF_DELETED;
                ++n;
            }
        }
        if (n == 0) return;
    } else {
        if (index >= m_file_list.size())
            return;
        auto &file = m_file_list[index];
        if ((file.flags & FF_DELETED) != 0)
            return;
        file.flags |= FF_DELETED;
    }
    if ((m_task_flags & FF_DELETED) == 0)
        DeleteFilesContinue();
}

struct PrinterFileSystem::Download : Progress
{
    size_t                      index;
    std::string                 name;
    std::string                 path;
    std::string                 local_path;
    std::string                 error;
    boost::filesystem::ofstream ofs;
    boost::uuids::detail::md5   boost_md5;
};

struct PrinterFileSystem::Upload : Progress
{
    std::string                 error;
    boost::uint32_t             frag_id{0};
    MD5_CTX                     ctx;
    boost::filesystem::ifstream ifs;
};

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
            download->local_path = (boost::filesystem::path(path) / file.name).string();
            file.download = download;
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
        download->local_path = (boost::filesystem::path(path) / file.name).string();
        file.download        = download;
    }
    boost::filesystem::create_directories(path);
    if ((m_task_flags & FF_DOWNLOAD) == 0)
        DownloadNextFile();
}





void PrinterFileSystem::DownloadCheckFiles(std::string const &path)
{
    for (size_t i = 0; i < m_file_list.size(); ++i) {
        auto &file = m_file_list[i];
        if (((file.flags & FF_DOWNLOAD) != 0 && file.download) || file.is_dir) continue;
        auto path2 = boost::filesystem::path(path) / file.name;
        boost::system::error_code ec;
        if (boost::filesystem::file_size(path2, ec) == file.size) {
            file.flags |= FF_DOWNLOAD;
            file.local_path = path2.string();
        }
    }
}

bool PrinterFileSystem::DownloadCheckFile(size_t index)
{
    if (index >= m_file_list.size()) return false;
    auto &file = m_file_list[index];
    if ((file.flags & FF_DOWNLOAD) == 0 || file.local_path.empty())
        return false;
    if (!boost::filesystem::exists(file.local_path)) {
        file.flags &= ~FF_DOWNLOAD;
        file.local_path.clear();
        SendChangedEvent(EVT_DOWNLOAD, index, file.local_path);
        return false;
    }
    return true;
}

void PrinterFileSystem::DownloadCancel(size_t index)
{
    if (index == (size_t) -1) return;
    if (index >= m_file_list.size()) return;
    auto &file = m_file_list[index];
    if ((file.flags & FF_DOWNLOAD) == 0 || !file.download) return;
    if (file.DownloadProgress() >= 0)
        CancelRequest(m_download_seq);
    else
        file.flags &= ~FF_DOWNLOAD, file.download.reset();
}

void PrinterFileSystem::FetchModel(size_t index, std::function<void(int, std::string const &)> callback)
{
    if (m_task_flags & FF_FETCH_MODEL)
        return;
    if (index == (size_t) -1) return;
    if (index >= m_file_list.size()) return;
    auto &file = m_file_list[index];
    Slic3r::GUI::files::FetchModel request;
    request.path = file.path;
    for (auto & meta : file.metadata) {
        if (boost::algorithm::starts_with(meta.first, "plate_thumbnail_"))
            request.plate_thumbnails.push_back(meta.second);
    }
    m_task_flags |= FF_FETCH_MODEL;
    std::shared_ptr<std::string> file_data(new std::string());
    m_fetch_model_seq = SendRequest<Void>(
        Slic3r::GUI::files::Request{std::move(request)},
        [file_data](Slic3r::GUI::files::Body const &body, Void &) -> int {
            // in work thread, continue recv
            // receive data
            const auto& data = std::get<Slic3r::GUI::files::ModelData>(body);
            if (!data.bytes.empty()) {
                *file_data += std::string(data.bytes.data(), data.bytes.size());
            } else if (data.metadata) {
                *file_data += nlohmann::json{{"estimated_time", data.metadata->estimated_time},
                                             {"filament_weight_total", data.metadata->filament_weight}}.dump();
            }
            return 0;
        },
        [this, file_data, callback](int result, Void const &) {
            if (result == CONTINUE) return;
            m_task_flags &= ~FF_FETCH_MODEL;
            if (result != 0) {
                auto iter = error_messages.find(result);
                if (iter != error_messages.end())
                    *file_data = _u8L(iter->second.c_str());
                else
                    file_data->clear();
            }
            callback(result, *file_data);
        });
}

void PrinterFileSystem::FetchModelCancel()
{
    if ((m_task_flags & FF_FETCH_MODEL) == 0) return;
    CancelRequests2({m_fetch_model_seq});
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

std::string PrinterFileSystem::File::Metadata(std::string const &key, std::string const &dflt) const
{
    auto iter = metadata.find(key);
    return iter == metadata.end() || iter->second.empty() ? dflt : iter->second;
}

PrinterFileSystem::UploadFile::~UploadFile()
{
    if (upload && upload->ifs.is_open()) {
        upload->ifs.close();
    }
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
    if (!m_stopped.load(std::memory_order_acquire) && (m_task_flags & FF_THUMNAIL) == 0)
        UpdateFocusThumbnail();
}

PrinterFileSystem::File const &PrinterFileSystem::GetFile(size_t index)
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

void PrinterFileSystem::Attached()
{
    boost::unique_lock lock(m_mutex);
    m_recv_thread = boost::thread([w = weak_from_this()] {
        boost::shared_ptr<PrinterFileSystem> s = w.lock();
        if (s) s->RecvMessageThread();
    });
}

void PrinterFileSystem::Start()
{
    boost::unique_lock l(m_mutex);
    if (m_suspended || !m_stopped) return;
    m_stopped = false;
    m_cond.notify_all();
}

void PrinterFileSystem::Retry()
{
    boost::unique_lock l(m_mutex);
    if (m_suspended) return;
    m_stopped = false;
    m_cond.notify_all();
}

void PrinterFileSystem::Suspend()
{
    boost::unique_lock l(m_mutex);
    m_suspended = true;
    m_stopped = true;
    m_cond.notify_all();
}

void PrinterFileSystem::Resume()
{
    boost::unique_lock l(m_mutex);
    m_suspended = false;
    m_cond.notify_all();
}

void PrinterFileSystem::SetUrl(std::string const &url)
{
    const bool real_target = url.size() >= 2;
    if (real_target) {
        m_opcp = false;
        ensure_placeholder_thumbnails(true);
    }
    boost::unique_lock l(m_mutex);
    QueuedMessage message;
    message.is_target = true;
    if (real_target)
        message.target.backend = ensure_native_backend_locked();
    message.target.value = url;
    m_messages.push_back(std::move(message));
    m_cond.notify_all();
}

void PrinterFileSystem::SetAgentTarget(std::string const &dev_id, Slic3r::GUI::files::ResolveFiles resolve)
{
    ensure_placeholder_thumbnails(false);
    boost::unique_lock l(m_mutex);
    m_opcp = true;
    QueuedMessage message;
    message.is_target = true;
    message.target.backend = ensure_agent_backend_locked(std::move(resolve));
    message.target.value = dev_id;
    m_messages.push_back(std::move(message));
    m_cond.notify_all();
}

Slic3r::GUI::IPrinterFileBackend* PrinterFileSystem::ensure_native_backend_locked()
{
    if (!m_native_backend)
        m_native_backend = Slic3r::GUI::make_printer_file_backend();
    return m_native_backend.get();
}

Slic3r::GUI::IPrinterFileBackend* PrinterFileSystem::ensure_agent_backend_locked(Slic3r::GUI::files::ResolveFiles resolve)
{
    if (!m_agent_backend)
        m_agent_backend = Slic3r::GUI::make_agent_file_backend(std::move(resolve));
    return m_agent_backend.get();
}

void PrinterFileSystem::Stop(bool quit)
{
    boost::unique_lock l(m_mutex);
    if (quit) {
        m_quit = true;
    } else if (m_stopped) {
        return;
    }
    m_stopped = true;
    m_cond.notify_all();
}

void PrinterFileSystem::SetUploadFile(const std::string &path, const std::string &name, const std::string &select_storage)
{
    boost::unique_lock l(m_mutex);
    if (!m_upload_file) {
        m_upload_file = std::make_unique<UploadFile>();
    }
    m_upload_file->path           = path;
    m_upload_file->name           = name;
    m_upload_file->select_storage = select_storage;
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

void PrinterFileSystem::DeleteFilesContinue()
{
    std::vector<size_t> indexes;
    std::vector<std::string> names;
    std::vector<std::string> paths;
    for (size_t i = 0; i < m_file_list.size(); ++i)
        if ((m_file_list[i].flags & FF_DELETED) && !m_file_list[i].name.empty()) {
            indexes.push_back(i);
            auto &file = m_file_list[i];
            if (file.path.empty())
                names.push_back(file.name);
            else
                paths.push_back(file.path);
            if (names.size() >= 64 || paths.size() >= 64)
                break;
        }
    m_task_flags &= ~FF_DELETED;
    if (names.empty() && paths.empty())
        return;
    const bool by_path = !paths.empty();
    Slic3r::GUI::files::Remove request;
    request.by_path = by_path;
    request.files   = by_path ? paths : names;
    m_task_flags |= FF_DELETED;
    auto type = std::make_pair(m_file_type, m_file_storage);
    SendRequest<Void>(
        Slic3r::GUI::files::Request{std::move(request)}, nullptr,
        [indexes, type, names = by_path ? paths : names, bypath = by_path, this](int, Void const &) {
            // TODO:
            for (size_t i = indexes.size() - 1; i != size_t(-1); --i)
                FileRemoved(type, indexes[i], names[i], bypath);
            SendChangedEvent(EVT_FILE_CHANGED, indexes.size());
            DeleteFilesContinue();
        });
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
    Slic3r::GUI::files::Download request;
    request.file = {file.name, file.path};
    SendChangedEvent(EVT_DOWNLOAD, index, m_file_list[index].name);
    std::shared_ptr<Download> download(m_file_list[index].download);
    download->index = index;
    download->name = file.name;
    download->path = file.path;
    m_task_flags |= FF_DOWNLOAD;
    m_download_seq = SendRequest<Progress>(
        Slic3r::GUI::files::Request{std::move(request)},
        [download](Slic3r::GUI::files::Body const &body, Progress &prog) -> int {
            // in work thread, continue recv
            const auto& chunk = std::get<Slic3r::GUI::files::DownloadChunk>(body);
            size_t size = chunk.bytes.size();
            prog.size   = chunk.offset;
            prog.total  = chunk.total;
            if (prog.size == 0) {
                download->ofs.open(download->local_path, std::ios::binary);
                if (!download->ofs) {
                    download->error = last_system_error();
                    wxLogWarning("PrinterFileSystem::DownloadNextFile open error: %s\n", wxString::FromUTF8(download->error));
                    return FILE_OPEN_ERR;
                }
            }
            if (download->total && (download->size != prog.size || download->total != prog.total)) {
                wxLogWarning("PrinterFileSystem::DownloadNextFile data error: %d != %d\n", download->size, prog.size);
            }
            // receive data
            download->ofs.write(chunk.bytes.data(), size);
            if (!download->ofs) {
                download->error = last_system_error();
                wxLogWarning("PrinterFileSystem::DownloadNextFile write error: %s\n", wxString::FromUTF8(download->error));
                return FILE_READ_WRITE_ERR;
            }
            download->boost_md5.process_bytes(chunk.bytes.data(), size);
            prog.size += size;
            download->total = prog.total;
            download->size = prog.size;
            if (prog.size < prog.total) { return 0; }
            download->ofs.close();
            int result = 0;
            if (chunk.checksum_error)
                return ERROR_JSON;
            std::string md5 = chunk.checksum.value_or(std::string());
            // check size and md5
            if (prog.size == prog.total) {
                boost::uuids::detail::md5::digest_type digest;
                download->boost_md5.get_digest(digest);
                for (int i = 0; i < 4; ++i) digest[i] = boost::endian::endian_reverse(digest[i]);
                std::string str_md5;
                const auto  char_digest = reinterpret_cast<const char *>(&digest[0]);
                boost::algorithm::hex(char_digest, char_digest + sizeof(digest), std::back_inserter(str_md5));
                if (!boost::iequals(str_md5, md5)) {
                    wxLogWarning("PrinterFileSystem::DownloadNextFile checksum error: %s != %s\n", str_md5, md5);
                    boost::system::error_code ec;
                    boost::filesystem::rename(download->local_path, download->local_path + ".tmp", ec);
                    result = FILE_CHECK_ERR;
                }
            } else {
                result = FILE_SIZE_ERR;
            }
            if (result != 0) {
                boost::system::error_code ec;
                boost::filesystem::remove(download->local_path, ec);
            }
            return result;
        },
        [this, download, type = std::make_pair(m_file_type, m_file_storage)](int result, Progress const &data) {
            int progress = data.total ? data.size * 100 / data.total : 0;
            if (result == CONTINUE) {
                if (download->progress == progress)
                    return;
            }
            download->progress = progress;
            if (download->index != size_t(-1)) {
                auto file_index = FindFile(type, download->index, download->path.empty() ? download->name : download->path, !download->path.empty());
                download->index = file_index.second;
                if (download->index != size_t(-1)) {
                    auto &file = file_index.first[download->index];
                    if (result == CONTINUE)
                        ;
                    else if (result == SUCCESS)
                        file.download.reset(), file.local_path = download->local_path;
                    else if (result == ERROR_CANCEL)
                        file.download.reset(), file.flags &= ~FF_DOWNLOAD;
                    else // FAILED
                        file.download.reset();
                    if (&file_index.first == &m_file_list)
                        SendChangedEvent(EVT_DOWNLOAD, download->index, result ? download->error : file.local_path, result);
                }
            }
            if (result != CONTINUE) DownloadNextFile();
        });
}

enum ThumbnailType
{
    OldThumbnail = 0,
    VideoThumbnail = 1,
    ModelMetadata = 2,
    ModelThumbnail = 3,
    FinishThumbnail
};

void PrinterFileSystem::UpdateFocusThumbnail()
{
    m_task_flags &= ~FF_THUMNAIL;
    if (m_suspended.load(std::memory_order_acquire))
        return;
    if (m_lock_start >= m_file_list.size() || m_lock_start >= m_lock_end)
        return;
    size_t start = m_lock_start;
    size_t end   = std::min(m_lock_end, GetCount());
    std::vector<File> names;
    std::vector<File> paths;
    for (; start < end; ++start) {
        auto &file = GetFile(start);
        if ((file.flags & FF_THUMNAIL) == 0) {
            if (m_file_type == F_MODEL) {
                const_cast<File &>(file).metadata.emplace("Time", "...");
                const_cast<File &>(file).metadata.emplace("Weight", "...");
            }
            if (file.path.empty())
                names.push_back({file.name, ""});
            else
                paths.push_back({file.name, file.path});
            if (names.size() >= 2 || paths.size() >= 2)
                break;
            if ((file.flags & FF_THUMNAIL_RETRY) != 0) {
                const_cast<File&>(file).flags &= ~FF_THUMNAIL_RETRY;
                break;
            }
        }
    }
    if (names.empty() && paths.empty())
        return;
    m_task_flags |= FF_THUMNAIL;
    UpdateFocusThumbnail2(std::make_shared<std::vector<File>>(paths.empty() ? names : paths),
        paths.empty() ? OldThumbnail : m_file_type == F_MODEL ? ModelMetadata : VideoThumbnail);
}

bool PrinterFileSystem::ParseThumbnail(File &file)
{
    std::istringstream iss(file.local_path, std::ios::binary);
    return ParseThumbnail(file, iss);
}

static std::string durationString(long duration)
{
    static boost::regex rx("^0d(0h)?");
    auto time = boost::format("%1%d%2%h%3%m") % (duration / 86400) % ((duration % 86400) / 3600) % ((duration % 3600) / 60);
    return boost::regex_replace(time.str(), rx, "");
}

bool PrinterFileSystem::ParseThumbnail(File &file, std::istream &is)
{
    Slic3r::DynamicPrintConfig config;
    Slic3r::Model              model;
    Slic3r::PlateDataPtrs      plate_data_list;
    Slic3r::Semver file_version;
    if (!Slic3r::load_gcode_3mf_from_stream(is, &config, &model, &plate_data_list, &file_version))
        return false;
    float time      = 0.f;
    float weight    = 0.f;
    for (auto &plate : plate_data_list) {
        time += atof(plate->gcode_prediction.c_str());
        weight += atof(plate->gcode_weight.c_str());
        if (!plate->gcode_file.empty() && !plate->thumbnail_file.empty())
            file.metadata.emplace("plate_thumbnail_" + std::to_string(plate->plate_index), plate->thumbnail_file);
    }
    file.metadata.emplace("Title", model.model_info->model_name);
    file.metadata.emplace("Time", durationString(round(time)));
    file.metadata.emplace("Weight", std::to_string(int(round(weight))) + 'g');
    auto thumbnail = model.model_info->metadata_items["Thumbnail"];
    if (thumbnail.empty() && !plate_data_list.empty()) {
        thumbnail = plate_data_list.front()->thumbnail_file;
    }
    file.metadata.emplace("Thumbnail", thumbnail);
    return true;
}

// The metadata an OPCP printer gives for a G-code file, in the fields of `files.metadata`,
// with the file's own picture.
void PrinterFileSystem::ParseMetadata(File &file, Slic3r::GUI::files::CardMetadata const &meta)
{
    if (meta.estimated_time > 0)
        file.metadata.emplace("Time", durationString(meta.estimated_time));
    if (meta.filament_weight > 0)
        file.metadata.emplace("Weight", std::to_string(int(round(meta.filament_weight))) + 'g');
    file.metadata.emplace("Thumbnail", "thumbnail");
}

void PrinterFileSystem::UpdateFocusThumbnail2(std::shared_ptr<std::vector<File>> files, int type)
{
    auto translator = [](Slic3r::GUI::files::Body const &body, File &file) -> int {
        const auto& preview = std::get<Slic3r::GUI::files::Preview>(body);
        if (preview.kind == Slic3r::GUI::files::Preview::Kind::Partial)
            return 0;
        if (preview.kind == Slic3r::GUI::files::Preview::Kind::Missing) {
            file.name = preview.name;
            file.path = preview.path;
            return FILE_SIZE_ERR;
        }
        switch (preview.kind) {
        case Slic3r::GUI::files::Preview::Kind::ModelArchive: {
            file.local_path.assign(preview.bytes.data(), preview.bytes.size());
            std::istringstream iss(file.local_path, std::ios::binary);
            ParseThumbnail(file, iss);
            break;
        }
        case Slic3r::GUI::files::Preview::Kind::Metadata:
            file.local_path.assign(preview.bytes.data(), preview.bytes.size());
            if (preview.metadata)
                ParseMetadata(file, *preview.metadata);
            break;
        case Slic3r::GUI::files::Preview::Kind::Image: {
            wxString mimetype = wxString::FromUTF8(preview.mime);
            wxMemoryInputStream mis(preview.bytes.data(), preview.bytes.size());
            file.thumbnail = wxImage(mis, mimetype);
            if (!file.thumbnail.IsOk()) {
                BOOST_LOG_TRIVIAL(info) << "PrinterFileSystem: parse thumbnail failed" << preview.bytes.size() << mimetype;
            }
            break;
        }
        case Slic3r::GUI::files::Preview::Kind::Missing:
        case Slic3r::GUI::files::Preview::Kind::Partial:
            break;
        }
        file.name = preview.name;
        file.path = preview.path;
        return 0;
    };
    auto callback = [this, files, type](int result, File const &file) {
        auto n    = file.name.find_last_of('.');
        auto name  = n == std::string::npos ? file.name : file.name.substr(0, n) + ".mp4";
        auto path = file.path;
        auto iter = path.empty() ? std::find_if(m_file_list.begin(), m_file_list.end(), [&name](auto &f) { return f.name == name; }) :
                                   std::find_if(m_file_list.begin(), m_file_list.end(), [&path](auto &f) { return f.path == path; });
        auto iter2 = path.empty() ? std::find_if(files->begin(), files->end(), [&name](auto &f) { return f.name == name; }) :
                                    std::find_if(files->begin(), files->end(), [&path](auto &f) { return f.path == path; });
        if (iter != m_file_list.end()) {
            if (type == ModelMetadata) {
                iter->metadata = file.metadata;
                auto thumbnail = iter->metadata["Thumbnail"];
                if (thumbnail.empty())
                    iter->flags |= FF_THUMNAIL; // DOTO: retry on fail
                int index       = iter - m_file_list.begin();
                SendChangedEvent(EVT_THUMBNAIL, index, file.name);
                if (iter2 != files->end())
                    iter2->metadata = file.metadata;
            } else {
                iter->flags |= FF_THUMNAIL; // DOTO: retry on fail
                if (file.thumbnail.IsOk()) {
                    iter->thumbnail = file.thumbnail;
                    int index       = iter - m_file_list.begin();
                    SendChangedEvent(EVT_THUMBNAIL, index, file.name);
                }
            }
        }
        if (iter2 != files->end())
            iter2->flags |= FF_THUMNAIL; // have received response
        if (result != CONTINUE) {
            if (result == ERROR_PIPE || m_suspended.load(std::memory_order_acquire)) {
                // Reconnecting or suspended: do not chain another thumbnail request, which
                // would spin queued callbacks and keep the GUI from draining its events.
                m_task_flags &= ~FF_THUMNAIL;
                return;
            }
            UpdateFocusThumbnail2(files, type == ModelMetadata ? ModelThumbnail : FinishThumbnail);
        }
    };
    if (type == OldThumbnail) {
        Slic3r::GUI::files::Pictures request;
        for (auto &file : *files)
            request.items.push_back({{file.name, ""}, ""});
        SendRequest<File>(Slic3r::GUI::files::Request{std::move(request)}, translator, callback);
        return;
    }
    if (type == VideoThumbnail) {
        Slic3r::GUI::files::Pictures request;
        for (auto &file : *files)
            request.items.push_back({{file.name, file.path}, "thumbnail"});
        SendRequest<File>(Slic3r::GUI::files::Request{std::move(request)}, translator, callback);
        return;
    }
    if (type == ModelMetadata) {
        Slic3r::GUI::files::Metadata request;
        for (auto &file : *files)
            request.paths.push_back(file.path);
        SendRequest<File>(Slic3r::GUI::files::Request{std::move(request)}, translator, callback);
        return;
    }
    // ModelThumbnail, FinishThumbnail
    std::vector<File> fails;
    for (auto &file : *files) {
        if ((file.flags & FF_THUMNAIL) == 0) {
            fails.push_back(file);
            file.flags |= FF_THUMNAIL;
        }
    }
    for (auto &file : fails) {
        auto iter = file.path.empty()
            ? std::find_if(m_file_list.begin(), m_file_list.end(), [&file](auto &f) { return f.path.empty() && f.name == file.name; })
            : std::find_if(m_file_list.begin(), m_file_list.end(), [&file](auto &f) { return f.path == file.path; });
        if (iter != m_file_list.end()) {
            if (type == ModelThumbnail) iter->metadata.clear();
            iter->flags |= fails.size() == 1 ? FF_THUMNAIL : FF_THUMNAIL_RETRY;
        }
    }
    if (type == ModelThumbnail) {
        Slic3r::GUI::files::Pictures request;
        for (auto &file : *files) {
            auto thumbnail = file.metadata["Thumbnail"];
            if (!thumbnail.empty()) {
                request.items.push_back({{file.name, file.path}, thumbnail});
                file.flags &= ~FF_THUMNAIL;
                file.local_path.clear();
            }
        }
        if (request.items.empty()) {
            UpdateFocusThumbnail();
            return;
        }
        SendRequest<File>(Slic3r::GUI::files::Request{std::move(request)}, translator, callback);
        return;
    }
    UpdateFocusThumbnail();
}

std::pair<PrinterFileSystem::FileList &, size_t> PrinterFileSystem::FindFile(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path)
{
    FileList & file_list = type == std::make_pair(m_file_type, m_file_storage) ?
                               m_file_list :
                               m_file_list_cache[type];
    if (index >= file_list.size() || (by_path ? file_list[index].path : file_list[index].name) != name) {
        auto iter = std::find_if(m_file_list.begin(), file_list.end(),
                [name, by_path](File &f) { return (by_path ? f.path : f.name) == name; });
        if (iter == m_file_list.end()) return {file_list, -1};
        index = std::distance(m_file_list.begin(), iter);
    }
    return {file_list, index};
}

void PrinterFileSystem::FileRemoved(std::pair<FileType, std::string> type, size_t index, std::string const &name, bool by_path)
{
    auto file_index = FindFile(type, index, name, by_path);
    if (file_index.second == size_t(-1))
        return;
    if (&file_index.first == &m_file_list) {
        auto removeFromGroup = [](std::vector<size_t> &group, size_t index, size_t total) {
            for (auto iter = group.begin(); iter != group.end(); ++iter) {
                size_t index2 = -1;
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
        size_t index2 = removeFromGroup(m_group_month, index, m_file_list.size());
        if (index2 < m_group_month.size()) {
            int index3 = removeFromGroup(m_group_year, index2, m_group_month.size());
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
    file_index.first.erase(file_index.first.begin() + index);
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
    wxCommandEvent *e = new CallbackEvent(callback, boost::weak_ptr(shared_from_this()));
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

boost::uint32_t PrinterFileSystem::RequestMediaAbility(int api_version)
{
    return SendRequest<MediaAbilityList>(
        Slic3r::GUI::files::Request{Slic3r::GUI::files::MediaAbility{api_version}},
        [](Slic3r::GUI::files::Body const &body, MediaAbilityList &list) -> int {
            list = std::get<Slic3r::GUI::files::StorageList>(body).storage;
            return 0;
        },
        [this](int result, MediaAbilityList list){
            if (result != 0) {
                m_last_error = result;
                m_media_ability_list.clear();
                SendChangedEvent(EVT_MEDIA_ABILITY_CHANGED, RequestMediaAbilityStatus::S_FAILED, "", m_last_error);
                return result;
            }

            m_media_ability_list.swap(list);
            SendChangedEvent(EVT_MEDIA_ABILITY_CHANGED, RequestMediaAbilityStatus::S_SUCCESS);
            return 0;
        });
}

void PrinterFileSystem::RequestUploadFile()
{
    if (!m_upload_file) {
        return;
    }

    m_upload_file->upload = std::make_unique<Upload>();
    boost::filesystem::path   path = boost::filesystem::path(m_upload_file->path);
    boost::system::error_code ec;
    boost::uint32_t           file_size = boost::filesystem::file_size(path, ec);

    Slic3r::GUI::files::BeginUpload request;
    request.storage = m_upload_file->select_storage;
    request.path    = m_upload_file->name;
    request.total   = file_size;
    m_upload_file->size          = file_size;
    m_upload_file->upload->total = file_size;

    m_upload_seq = SendRequest(
        Slic3r::GUI::files::Request{std::move(request)},
        [this](int result, Slic3r::GUI::files::Unpack const &unpack) -> int {
            if (result != SUCCESS && result != CONTINUE && result != FILE_EXIST) {
                std::string error_msg = "";
                if (result == ERROR_CANCEL) {
                    error_msg = _u8L("User cancels task.");
                } else if (result == FILE_READ_WRITE_ERR || result == FILE_OPEN_ERR) {
                    error_msg = _u8L("Failed to read file, please try again.");
                }
                wxLogWarning("PrinterFileSystem::UploadFile error: %d\n", result);
                SendChangedEvent(EVT_UPLOAD_CHANGED, FF_UPLOADCANCEL, error_msg, result);
            } else if (result == SUCCESS) {
                SendChangedEvent(EVT_UPLOADING, 100);
                SendChangedEvent(EVT_UPLOAD_CHANGED, FF_UPLOADDONE);
            } else if (result == CONTINUE || result == FILE_EXIST) {
                if (m_upload_file) {
                    Slic3r::GUI::files::Body body = unpack();
                    const auto& ready = std::get<Slic3r::GUI::files::UploadReady>(body);
                    m_upload_file->chunk_size   = ready.chunk_kib;
                    m_upload_file->upload->size = ready.offset;
                    m_upload_file->flags |= FF_UPLOADING;
                }

                {
                    boost::unique_lock l(m_mutex);
                    auto cb = [this, upload_file = m_upload_file, seq = m_upload_seq](Slic3r::GUI::files::Outgoing &outgoing) -> int {
                        return UploadFileTask(upload_file, seq, outgoing);
                    };
                    m_produce_message_cb_map[m_upload_seq] = cb;
                }

                return CONTINUE;
            }

            // reset m_upload_file
            if (m_upload_file) {
                if (m_upload_file->upload->ifs.is_open()) {
                    m_upload_file->upload->ifs.close();
                }
                m_upload_file.reset();
            }
            return result;
        });
}

int PrinterFileSystem::UploadFileTask(std::shared_ptr<UploadFile> upload_file, boost::uint64_t seq, Slic3r::GUI::files::Outgoing &outgoing)
{
    if (!upload_file)
        return FILE_OPEN_ERR;

    if (!(upload_file->flags & FF_UPLOADING))
        return FILE_OPEN_ERR;

    Slic3r::GUI::IPrinterFileBackend* backend = active_backend();
    if (!backend)
        return FILE_OPEN_ERR;

    auto &upload = upload_file->upload;
    if (!upload->ifs.is_open()) {
        upload->ifs.open(upload_file->path, std::ios::binary);
        if (!upload_file->upload->ifs) {
            wxLogWarning("PrinterFileSystem::UploadFile open error: %s\n", wxString::FromUTF8(upload_file->path));
            return FILE_OPEN_ERR;
        }
        MD5_Init(&upload->ctx);
    }

    const boost::uint32_t buffer_size = upload_file->chunk_size * 1024;
    char *buffer = new char[buffer_size];

    upload->ifs.seekg(upload->size, std::ios::beg);
    upload->ifs.read(buffer, buffer_size);
    boost::int32_t read_size = upload->ifs.gcount();

    if (read_size <= 0) {
        wxLogWarning("PrinterFileSystem::Upload read error.\n");
        upload->ifs.close();

        if (buffer) {
            delete[] buffer;
            buffer = nullptr;
        }
        return FILE_READ_WRITE_ERR;
    }

    Slic3r::GUI::files::UploadChunk chunk;
    chunk.fragment = upload->frag_id;
    chunk.offset   = upload->size;

    MD5_Update(&upload->ctx, buffer, read_size);
    upload->size += read_size;
    if (upload->size == upload->total) {
        unsigned char digest[16];
        MD5_Final(digest, &upload->ctx);
        char md5_str[33];
        for (int j = 0; j < 16; j++) { sprintf(&md5_str[j * 2], "%02X", (unsigned int) digest[j]); }
        std::string md5_out = std::string(md5_str);
        std::transform(md5_out.begin(), md5_out.end(), md5_out.begin(), ::tolower);

        chunk.checksum = md5_out;
        // OutputDebugStringA(md5_out.c_str());
        // OutputDebugStringA("\n");
    }

    if (m_upload_file && m_upload_file->flags & FF_UPLOADING) {
        upload->frag_id++;
        upload->progress = upload->size * 100 / upload->total;
        int progress     = upload->progress == 100 ? 99 : upload->progress;
        SendChangedEvent(EVT_UPLOADING, progress);
    }

    chunk.bytes.assign(buffer, static_cast<std::size_t>(read_size));
    auto prepared = backend->prepare(static_cast<Slic3r::GUI::files::RequestId>(seq), Slic3r::GUI::files::Request{std::move(chunk)});
    outgoing = std::move(prepared.outgoing);

    if (buffer) {
        delete[] buffer;
        buffer = nullptr;
    }

    if (upload->size == upload->total) {
        upload->ifs.close();
        return SUCCESS;
    }

    return CONTINUE;
}

PrinterFileSystem::MediaAbilityList PrinterFileSystem::GetMediaAbilityList() const
{
    return m_media_ability_list;
}

void PrinterFileSystem::CancelUploadTask(bool send_cancel_req)
{
    if (!m_upload_file)
        return;

    {
        boost::unique_lock l(m_mutex);
        if (m_produce_message_cb_map.find(m_upload_seq) != m_produce_message_cb_map.end())
            m_produce_message_cb_map.erase(m_upload_seq);
        if (m_upload_file->upload->ifs.is_open()) {
            m_upload_file->upload->ifs.close();
        }
        m_upload_file.reset();
    }

    if (send_cancel_req) {
        CancelRequest(m_upload_seq);
    } else {
        CancelRequests2({m_upload_seq});
    }
}

boost::uint32_t PrinterFileSystem::SendRequest(Slic3r::GUI::files::Request request, Handler callback)
{
    if (!m_connected) {
        Retry();
        callback(ERROR_PIPE, empty_body_source());
        return 0;
    }
    Slic3r::GUI::IPrinterFileBackend* backend = active_backend();
    if (!backend) {
        Retry();
        callback(ERROR_PIPE, empty_body_source());
        return 0;
    }
    boost::uint32_t seq = m_sequence + m_callbacks.size();
    Slic3r::GUI::files::Prepared prepared = backend->prepare(seq, std::move(request));
    boost::unique_lock l(m_mutex);
    if (m_suspended) {
        l.unlock();
        callback(ERROR_PIPE, empty_body_source());
        return 0;
    }
    if (!m_connected || active_backend() != backend) {
        l.unlock();
        Retry();
        callback(ERROR_PIPE, empty_body_source());
        return 0;
    }
    QueuedMessage message;
    message.outgoing = std::move(prepared.outgoing);
    m_messages.push_back(std::move(message));
    m_callbacks.emplace_back(Pending{std::move(prepared.unpack), std::move(callback)});
    m_cond.notify_all();
    return seq;
}

void PrinterFileSystem::CancelRequest(boost::uint32_t seq) { CancelRequests({seq}); }

void PrinterFileSystem::CancelRequests(std::vector<boost::uint32_t> const &seqs)
{
    Slic3r::GUI::files::TaskIds tasks;
    for (auto seq : seqs)
        tasks.push_back(seq);
    SendRequest(Slic3r::GUI::files::Request{Slic3r::GUI::files::Cancel{std::move(tasks)}},
        [this](int result, Slic3r::GUI::files::Unpack const &unpack) -> int {
            if (result != 0) return result;
            Slic3r::GUI::files::Body body = unpack();
            const auto& cancelled = std::get<Slic3r::GUI::files::Cancelled>(body);
            std::vector<boost::uint32_t> seqs;
            for (auto task : cancelled.tasks)
                seqs.push_back(task);
            CancelRequests2(seqs);
            return 0;
        });
}

void PrinterFileSystem::CancelRequests2(std::vector<boost::uint32_t> const &seqs)
{
    std::vector<std::pair<boost::uint32_t, Pending>> callbacks;
    boost::unique_lock      l(m_mutex);
    for (auto &f : seqs) {
        boost::uint32_t seq = f;
        seq -= m_sequence;
        if (size_t(seq) >= m_callbacks.size()) continue;
        auto &c = m_callbacks[seq];
        if (!c) continue;
        callbacks.emplace_back(f, *c);
        c = std::nullopt;

        // erase m_produce_message_cb
        if (m_produce_message_cb_map.find(seq) != m_produce_message_cb_map.end())
            m_produce_message_cb_map.erase(seq);
    }
    while (!m_callbacks.empty() && !m_callbacks.front()) {
        m_callbacks.pop_front();
        ++m_sequence;
    }
    l.unlock();
    for (auto &c : callbacks) {
        wxLogInfo("PrinterFileSystem::CancelRequests2: %u\n", c.first);
        c.second.handler(ERROR_CANCEL, empty_body_source());
    }
}

void PrinterFileSystem::RecvMessageThread()
{
    boost::unique_lock l(m_mutex);
    Reconnect(l, 0);
    while (true) {
        if (m_suspended && !m_quit) {
            // Close promptly and fail pending work; Start()/Retry() stay gated until Resume().
            m_produce_message_cb_map.clear();
            Reconnect(l, ERROR_PIPE);
            continue;
        }
        if (m_stopped && (m_quit || (m_messages.empty() && m_callbacks.empty()))) {
            Reconnect(l, 0); // Close and wait start again
            if (m_quit) {
                // clear callbacks first
                auto callbacks(std::move(m_callbacks));
                break;
            }
        }
        if (m_messages.empty() && !m_produce_message_cb_map.empty()) {
            auto it = m_produce_message_cb_map.begin();
            while(it != m_produce_message_cb_map.end()) {
                Slic3r::GUI::files::Outgoing outgoing;
                auto            prodeuce_message_cb = it->second;
                l.unlock();
                int res = prodeuce_message_cb(outgoing);
                l.lock();
                if (!m_connected && (res == CONTINUE || res == SUCCESS))
                    res = ERROR_PIPE;
                if (res == CONTINUE || res == SUCCESS) {
                    QueuedMessage message;
                    message.outgoing = std::move(outgoing);
                    m_messages.push_back(std::move(message));
                    if (res == SUCCESS) {
                        it = m_produce_message_cb_map.erase(it);
                        continue;
                    }
                    it++;
                } else {
                    int seq2 = it->first - m_sequence;
                    // erase it
                    it = m_produce_message_cb_map.erase(it);
                    if (size_t(seq2) >= m_callbacks.size())
                        continue;
                    auto c = m_callbacks[seq2];
                    if (!c)
                        continue;;
                    m_callbacks[seq2] = std::nullopt;
                    if (seq2 == 0) {
                        // if produce message return error, erase callback and sequence should plus
                        while (!m_callbacks.empty() && !m_callbacks.front()) {
                            m_callbacks.pop_front();
                            ++m_sequence;
                        }
                    }

                    l.unlock();
                    c->handler(res, empty_body_source());
                    l.lock();
                }
            }
        }
        if (!m_messages.empty()) {
            auto & queued = m_messages.front();
            int n = 0;
            if (queued.is_target) {
                Slic3r::GUI::IPrinterFileBackend* backend = active_backend();
                if (backend) {
                    Slic3r::GUI::files::Outgoing raw = backend->raw_outgoing(queued.target.value);
                    raw.trace();
                    l.unlock();
                    n = raw.send();
                    l.lock();
                }
            } else {
                queued.outgoing.trace();
                l.unlock();
                n = queued.outgoing.send();
                l.lock();
            }
            if (n == 0)
                m_messages.pop_front();
            else if (n != Slic3r::GUI::IPrinterFileBackend::would_block) {
                Reconnect(l, n);
                continue;
            }
        }
        Slic3r::GUI::IPrinterFileBackend* read_backend = active_backend();
        l.unlock();
        int n = read_backend ? read_backend->read() : Slic3r::GUI::IPrinterFileBackend::would_block;
        l.lock();
        if (n == 0) {
            HandleResponse(l);
        } else if (n == Slic3r::GUI::IPrinterFileBackend::stream_end) {
            m_stopped = true;
            Reconnect(l, m_status == ListSyncing ? ERROR_RES_BUSY : ERROR_PIPE);
        } else if (n == Slic3r::GUI::IPrinterFileBackend::would_block) {
            m_cond.timed_wait(l, boost::posix_time::milliseconds(m_messages.empty() && m_callbacks.empty() ? 1000 : 20));
        } else {
            Reconnect(l, n);
        }
    } // while
}

void PrinterFileSystem::HandleResponse(boost::unique_lock<boost::mutex> &l)
{
    Slic3r::GUI::IPrinterFileBackend* backend = active_backend();
    Slic3r::GUI::files::Header header;
    if (!backend || !backend->decode_header(header))
        return;
    int seq    = static_cast<int>(header.sequence);
    int result = header.result;
    int seq2   = seq - m_sequence;
    if (size_t(seq2) >= m_callbacks.size()) return;
    auto pending = m_callbacks[seq2];
    if (!pending) return;
    l.unlock();
    int result2 = pending->handler(result, pending->unpack);
    l.lock();
    if (result2 != CONTINUE) {
        int seq2          = seq - m_sequence;
        m_callbacks[seq2] = std::nullopt;
        if (seq2 == 0) {
            while (!m_callbacks.empty() && !m_callbacks.front()) {
                m_callbacks.pop_front();
                ++m_sequence;
            }
        }
        if (result == CONTINUE) {
            l.unlock();
            CancelRequest(seq);
            l.lock();
        }

        // error should erase m_produce_message_cb
        if (m_produce_message_cb_map.find(seq2) != m_produce_message_cb_map.end()) {
            m_produce_message_cb_map.erase(seq2);
        }
    }
}

void PrinterFileSystem::Reconnect(boost::unique_lock<boost::mutex> &l, int result)
{
    if (m_connected) {
        m_connected = false;
        Slic3r::GUI::IPrinterFileBackend* closing = m_active_backend.exchange(nullptr, std::memory_order_acq_rel);
        wxLogMessage("PrinterFileSystem::Reconnect close %d", result);
        l.unlock();
        if (closing)
            closing->close();
        l.lock();
    }
    if (m_quit)
        return;
    while(!m_callbacks.empty()) {
        auto c = std::move(m_callbacks.front());
        m_callbacks.pop_front();
        ++m_sequence;
        if (c) c->handler(result, empty_body_source());
    }
    m_messages.clear();
    if (result && !m_suspended)
        m_cond.timed_wait(l, boost::posix_time::seconds(10));


    while (true) {
        while (m_stopped) {
            if (m_quit)
                return;
           m_status = Status::Reconnecting;
           SendChangedEvent(EVT_STATUS_CHANGED, m_status);
           m_cond.wait(l);
        }
        wxLogMessage("PrinterFileSystem::Reconnect Initializing");
        m_status = Status::Initializing;
        m_last_error = 0;
        SendChangedEvent(EVT_STATUS_CHANGED, m_status);
        // wait for url
        while (!m_stopped && m_messages.empty())
            m_cond.wait(l);
        if (m_stopped || m_messages.empty()) continue;
        ConnectionTarget target;
        if (m_messages.front().is_target)
            target = m_messages.front().target;
        m_messages.clear();
        if (target.backend == nullptr) {
            wxLogMessage("PrinterFileSystem::Reconnect Initialize failed: %s", wxString::FromUTF8(target.value));
            m_last_error = atoi(target.value.c_str());
            if (m_last_error == 0)
                m_stopped = true;
        } else {
            Slic3r::GUI::IPrinterFileBackend* backend = target.backend;
            m_active_backend.store(backend, std::memory_order_release);
            wxLogInfo("PrinterFileSystem::Reconnect Initialized: %s", wxString::FromUTF8(target.value));
            l.unlock();
            m_status = Status::Connecting;
            wxLogMessage("PrinterFileSystem::Reconnect Connecting");
            SendChangedEvent(EVT_STATUS_CHANGED, m_status);
            int ret = backend->open(target.value);

            if (ret == 0)
            {
                auto                             start_time = boost::posix_time::microsec_clock::universal_time();
                boost::posix_time::time_duration timeout    = boost::posix_time::seconds(3);
                do{
                    ret = backend->start();
                    if (ret == Slic3r::GUI::IPrinterFileBackend::would_block)
                        boost::this_thread::sleep(boost::posix_time::milliseconds(100));

                     auto now = boost::posix_time::microsec_clock::universal_time();
                    if (now - start_time > timeout) {
                        BOOST_LOG_TRIVIAL(warning) << "StartStream timeout after 5 seconds.";
                        break;
                    }

                } while (ret == Slic3r::GUI::IPrinterFileBackend::would_block &&
                         !m_stopped.load(std::memory_order_acquire));
            }
            l.lock();
            if (ret == 0) {
                m_connected = true;
                wxLogMessage("PrinterFileSystem::Reconnect Connected");
                break;
            } else if (ret == 1) {
                m_stopped = true;
                ret = ERROR_RES_BUSY;
            }
            // Detach before unlocking so no request can prepare against a closing backend,
            // and close outside m_mutex so a stalled native close cannot block Suspend/Resume.
            m_active_backend.store(nullptr, std::memory_order_release);
            l.unlock();
            backend->close();
            l.lock();
            m_last_error = ret;
        }
        wxLogMessage("PrinterFileSystem::Reconnect Failed");
        m_status = Status::Failed;

        SendChangedEvent(EVT_STATUS_CHANGED, m_status, "", target.backend == nullptr ? 1 : m_last_error);
        if (!m_suspended.load(std::memory_order_acquire))
            m_cond.timed_wait(l, boost::posix_time::seconds(10));
    }

#ifdef PRINTER_FILE_SYSTEM_TEST
    PostCallback([this] { SendChangedEvent(EVT_FILE_CHANGED); });
#else
    PostCallback([this] {
        m_task_flags = 0;
        m_status     = Status::ListSyncing;
        SendChangedEvent(EVT_STATUS_CHANGED, m_status);
        });
#endif
}
