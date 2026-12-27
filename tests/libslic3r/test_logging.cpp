#include <catch2/catch_test_macros.hpp>

#include <boost/filesystem/path.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/core/core.hpp>
#include <boost/log/trivial.hpp>
#include <fstream>
#include <string>

#include "libslic3r/Utils.hpp"
#include "test_utils.hpp"

using namespace Slic3r;

namespace {
// Points data_dir() at dir and undoes what set_log_path_and_level() changes. The file sink is removed
// because it recreates its folder on every record, and later tests would write logs into the removed temp dir.
struct ScopedLogSetup
{
    explicit ScopedLogSetup(const boost::filesystem::path &dir) : previous_data_dir(data_dir()) { set_data_dir(dir.string()); }
    ~ScopedLogSetup()
    {
        boost::log::core::get()->remove_all_sinks();
        set_data_dir(previous_data_dir);
    }
    ScopedLoggingLevel level;
    std::string        previous_data_dir;
};

void write_file(const boost::filesystem::path &path) { std::ofstream(path.string()) << 'x'; }
} // namespace

TEST_CASE("Logging does not throw when the log directory cannot be created", "[Logging]")
{
    ScopedTemporaryDir temp("orca-logging");
    const boost::filesystem::path blocker = temp.path() / "blocker";
    write_file(blocker);
    // A path below a regular file can never be created, on Windows or on POSIX.
    ScopedLogSetup setup(blocker / "data");

    CHECK_NOTHROW(set_log_path_and_level("logging-test", 3));
    CHECK_NOTHROW([] { BOOST_LOG_TRIVIAL(info) << "log record with an unwritable data directory"; }());
}

TEST_CASE("Logging does not throw when the log file cannot be opened", "[Logging]")
{
    ScopedTemporaryDir temp("orca-logging");
    // A regular file where the log folder belongs passes the folder check, so only opening the file fails.
    write_file(temp.path() / "log");
    ScopedLogSetup setup(temp.path());

    CHECK_NOTHROW(set_log_path_and_level("logging-test", 3));
    CHECK_NOTHROW([] { BOOST_LOG_TRIVIAL(info) << "log record that cannot be written"; }());
}
