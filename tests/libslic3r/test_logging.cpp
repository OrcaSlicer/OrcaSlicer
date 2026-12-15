#include <catch2/catch_test_macros.hpp>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <fstream>
#include <string>

#include "libslic3r/Utils.hpp"
#include "test_utils.hpp"

using namespace Slic3r;

// An unwritable or missing data directory used to abort startup: the log backend throws
// when it cannot open the file, and the exception from the error handler left the process
// there. Creating the log directory must not throw, and logging must survive the failure.
TEST_CASE("Logging does not throw when the log directory cannot be created", "[Logging]")
{
    ScopedTemporaryDir temp("orca-logging");
    const boost::filesystem::path blocker = temp.path() / "blocker";
    {
        std::ofstream(blocker.string()) << 'x';
    }
    REQUIRE(boost::filesystem::is_regular_file(blocker));

    // A path below a regular file can never be created, on Windows or on POSIX.
    const boost::filesystem::path blocked_data_dir = blocker / "data";

    // Restore the previous data directory even when an assertion fails.
    struct DataDirGuard {
        std::string previous;
        explicit DataDirGuard(const std::string &dir) : previous(data_dir()) { set_data_dir(dir); }
        ~DataDirGuard() { set_data_dir(previous); }
    } guard(blocked_data_dir.string());

    REQUIRE(data_dir() == blocked_data_dir.string());

    CHECK_NOTHROW(set_log_path_and_level("logging-test", 3));
    CHECK_NOTHROW([&] {
        BOOST_LOG_TRIVIAL(info) << "log record with an unwritable data directory";
    }());
    CHECK_FALSE(boost::filesystem::exists(blocked_data_dir));
}
