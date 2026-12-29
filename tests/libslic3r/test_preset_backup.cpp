#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <iterator>
#include <string>

#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"
#include "test_utils.hpp"

#ifdef _WIN32
#include <algorithm>
#include <cstddef>
#include <windows.h>
#include <winioctl.h>
#endif

using namespace Slic3r;

namespace {

namespace fs = boost::filesystem;

// data_dir() is a process-wide global that the backup reads; scope it to the test.
struct ScopedDataDir
{
    std::string previous = data_dir();
    explicit ScopedDataDir(const fs::path &dir) { set_data_dir(dir.string()); }
    ~ScopedDataDir() { set_data_dir(previous); }
};

// Uses a junction on Windows, which any user can create; a directory symlink there needs a privilege.
bool create_linked_directory(const fs::path &link, const fs::path &target)
{
#ifdef _WIN32
    // The mount point reparse buffer, which ntifs.h declares but the user-mode SDK does not ship.
    struct MountPointReparseBuffer
    {
        ULONG  ReparseTag;
        USHORT ReparseDataLength;
        USHORT Reserved;
        USHORT SubstituteNameOffset;
        USHORT SubstituteNameLength;
        USHORT PrintNameOffset;
        USHORT PrintNameLength;
        WCHAR  PathBuffer[2048];
    };

    if (!::CreateDirectoryW(link.wstring().c_str(), nullptr))
        return false;
    const HANDLE handle = ::CreateFileW(link.wstring().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;

    const std::wstring print_name = fs::absolute(target).make_preferred().wstring();
    const std::wstring substitute = L"\\??\\" + print_name;
    // The two names are stored one after the other, each with its own terminator.
    const size_t path_bytes = (substitute.size() + print_name.size() + 2) * sizeof(WCHAR);
    MountPointReparseBuffer buffer{};
    if (path_bytes > sizeof(buffer.PathBuffer)) {
        ::CloseHandle(handle);
        return false;
    }
    buffer.ReparseTag           = IO_REPARSE_TAG_MOUNT_POINT;
    buffer.SubstituteNameOffset = 0;
    buffer.SubstituteNameLength = static_cast<USHORT>(substitute.size() * sizeof(WCHAR));
    buffer.PrintNameOffset      = static_cast<USHORT>((substitute.size() + 1) * sizeof(WCHAR));
    buffer.PrintNameLength      = static_cast<USHORT>(print_name.size() * sizeof(WCHAR));
    std::copy(substitute.begin(), substitute.end(), buffer.PathBuffer);
    std::copy(print_name.begin(), print_name.end(), buffer.PathBuffer + substitute.size() + 1);
    // ReparseDataLength covers the four name fields and the names, not the tag, length and reserved field.
    buffer.ReparseDataLength = static_cast<USHORT>(4 * sizeof(USHORT) + path_bytes);

    DWORD      returned = 0;
    const BOOL ok       = ::DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &buffer,
                                            static_cast<DWORD>(offsetof(MountPointReparseBuffer, SubstituteNameOffset)) +
                                                buffer.ReparseDataLength,
                                            nullptr, 0, &returned, nullptr);
    ::CloseHandle(handle);
    return ok != FALSE;
#else
    boost::system::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    return !ec;
#endif
}

void write_preset_file(const fs::path &path, const std::string &contents)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path.string()) << contents;
}

std::string read_file(const fs::path &path)
{
    std::ifstream in(path.string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// scope is destroyed before dir, so data_dir() goes back while the folder it names still exists.
struct UserFolder
{
    ScopedTemporaryDir dir{"orca-user-backup"};
    ScopedDataDir      scope{dir.path()};

    UserFolder() { write_preset_file(presets() / PRESET_PRINT_NAME / "Local.json", R"({"name":"Local"})"); }

    fs::path presets() const { return dir.path() / PRESET_USER_DIR / DEFAULT_USER_FOLDER_NAME; }
    fs::path backup() const { return dir.path() / ("user_backup-v" + std::string(SoftFever_VERSION)); }
};

} // namespace

TEST_CASE("The user folder backup copies what a linked preset folder holds instead of linking to it again",
          "[Preset][Backup]")
{
    UserFolder user;

    const fs::path elsewhere = user.dir.path() / "elsewhere";
    write_preset_file(elsewhere / "Linked.json", R"({"name":"Linked"})");
    if (!create_linked_directory(user.presets() / PRESET_FILAMENT_NAME, elsewhere))
        SKIP("this platform cannot create a linked directory without extra privileges");

    const PresetBundle bundle;
    REQUIRE(bundle.backup_user_folder());

    const fs::path backup = user.backup() / DEFAULT_USER_FOLDER_NAME;
    CHECK(read_file(backup / PRESET_PRINT_NAME / "Local.json") == R"({"name":"Local"})");
    CHECK(read_file(backup / PRESET_FILAMENT_NAME / "Linked.json") == R"({"name":"Linked"})");
    // A link here would point the backup at the presets it is meant to copy.
    CHECK_FALSE(fs::is_symlink(fs::symlink_status(backup / PRESET_FILAMENT_NAME)));
    CHECK(read_file(elsewhere / "Linked.json") == R"({"name":"Linked"})");
    // The backup is taken once for a version, so a second call leaves the one already there.
    CHECK_FALSE(bundle.backup_user_folder());
    CHECK(read_file(backup / PRESET_FILAMENT_NAME / "Linked.json") == R"({"name":"Linked"})");
}

TEST_CASE("The user folder backup keeps the presets it can reach when a linked folder's target is gone",
          "[Preset][Backup]")
{
    UserFolder user;

    const fs::path elsewhere = user.dir.path() / "elsewhere";
    fs::create_directories(elsewhere);
    if (!create_linked_directory(user.presets() / PRESET_FILAMENT_NAME, elsewhere))
        SKIP("this platform cannot create a linked directory without extra privileges");
    REQUIRE(fs::remove(elsewhere));

    const PresetBundle bundle;
    REQUIRE(bundle.backup_user_folder());

    const fs::path backup = user.backup() / DEFAULT_USER_FOLDER_NAME;
    CHECK(read_file(backup / PRESET_PRINT_NAME / "Local.json") == R"({"name":"Local"})");
    CHECK_FALSE(fs::exists(backup / PRESET_FILAMENT_NAME));
}

TEST_CASE("The user folder backup gives up on a linked folder that leads back into the user folder",
          "[Preset][Backup]")
{
    UserFolder user;

    if (!create_linked_directory(user.presets() / PRESET_FILAMENT_NAME, user.dir.path() / PRESET_USER_DIR))
        SKIP("this platform cannot create a linked directory without extra privileges");

    const PresetBundle bundle;
    CHECK_FALSE(bundle.backup_user_folder());
    // The cleanup removes the part copy the failed walk wrote.
    CHECK_FALSE(fs::exists(user.backup()));
}
