#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_test_run_info.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <slic3r/plugin/PluginManager.hpp>
#include <slic3r/plugin/PythonInterpreter.hpp>

#include <boost/filesystem/path.hpp>
#include <boost/nowide/filesystem.hpp>

#include "catch2/interfaces/catch_interfaces_reporter.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/Http.hpp"

namespace {

// Converts narrow boost paths as UTF-8 for the whole run, as the app does from startup
// (boost::nowide::nowide_filesystem() in OrcaSlicer.cpp). The plugin and script code relies on
// it, and without it Windows reads a path in the ANSI code page, which a machine set to UTF-8
// hides and a non-ASCII path on any other breaks.
// Also points resources_dir() at the repository's resources, as the app points it at its own before
// anything reads them, so what is built once from them, such as the preferences table's environment
// images, is built as in the app. A test that needs other resources sets them for its own duration.
class AppPathConversion final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo&) override
    {
        boost::nowide::nowide_filesystem();
        Slic3r::set_resources_dir(boost::filesystem::path(PROFILES_DIR).parent_path().string());
    }
};

// Finalizes the embedded interpreter once, after the last test case, and never between cases.
// CPython cannot be reinitialized after Py_Finalize (a second init aborts inside _datetime), and
// the app likewise finalizes it only at exit, so the per-test fixtures tear down only the
// PluginManager. Running at the end of the run, rather than from a static destructor, also keeps
// shutdown()'s logging ahead of boost::log's teardown.
class PythonInterpreterRunEnd final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunEnded(const Catch::TestRunStats&) override
    {
        if (!Slic3r::PythonInterpreter::instance().is_initialized())
            return;
        Slic3r::PluginManager::instance().shutdown();
        Slic3r::PythonInterpreter::instance().shutdown();
    }
};

} // namespace

CATCH_REGISTER_LISTENER(AppPathConversion)
CATCH_REGISTER_LISTENER(PythonInterpreterRunEnd)

TEST_CASE("Check SSL certificates paths", "[Http][NotWorking]") {
    
    Slic3r::Http g = Slic3r::Http::get("https://github.com/");
    
    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });
    
    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });
    
    g.perform_sync();
    
    REQUIRE(status == 200);
}

TEST_CASE("Http digest authentication", "[Http][NotWorking]") {
    Slic3r::Http g = Slic3r::Http::get("https://httpbingo.org/digest-auth/auth/guest/guest");

    g.auth_digest("guest", "guest");

    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });

    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });

    g.perform_sync();

    REQUIRE(status == 200);
}

TEST_CASE("Http basic authentication", "[Http][NotWorking]") {
    Slic3r::Http g = Slic3r::Http::get("https://httpbingo.org/basic-auth/guest/guest");

    g.auth_basic("guest", "guest");

    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });

    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });

    g.perform_sync();

    REQUIRE(status == 200);
}
