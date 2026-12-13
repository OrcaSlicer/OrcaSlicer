#include "GUI_Init.hpp"

#include "libslic3r/AppConfig.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/InstanceCheck.hpp"
#include "slic3r/GUI/Mcp/LaunchRun.hpp"
#ifdef __APPLE__
#include "slic3r/GUI/DeepLinkHandlerMac.h"
#endif
#include "slic3r/GUI/format.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/I18N.hpp"

// To show a message box if GUI initialization ends up with an exception thrown.
#include <string>
#include <vector>
#include <utility>
#include <wx/init.h>
#include "libslic3r/Exception.hpp"
#include <boost/log/trivial.hpp>
#include <ostream>
#include <exception>
#include <wx/msgdlg.h>

#include <boost/nowide/iostream.hpp>
#include <boost/nowide/convert.hpp>
#include <wx/string.h>

#if __APPLE__
    #include <signal.h>
#endif // __APPLE__

namespace Slic3r {
namespace GUI {

const std::vector<std::pair<int, int>> OpenGLVersions::core    = { {3,2}, {3,3}, {4,0}, {4,1}, {4,2}, {4,3}, {4,4}, {4,5}, {4,6} };

int GUI_Run(GUI_InitParams &params)
{
#if __APPLE__
    // On OSX, we use boost::process::spawn() to launch new instances of PrusaSlicer from another PrusaSlicer.
    // boost::process::spawn() sets SIGCHLD to SIGIGN for the child process, thus if a child PrusaSlicer spawns another
    // subprocess and the subrocess dies, the child PrusaSlicer will not receive information on end of subprocess
    // (posix waitpid() call will always fail).
    // https://jmmv.dev/2008/10/boostprocess-and-sigchld.html
    // The child instance of PrusaSlicer has to reset SIGCHLD to its default, so that posix waitpid() and similar continue to work.
    // See GH issue #5507
    signal(SIGCHLD, SIG_DFL);
#endif // __APPLE__

    //BBS: remove the try-catch and let exception goto above
    try {
        //GUI::GUI_App* gui = new GUI::GUI_App(params.start_as_gcodeviewer ? GUI::GUI_App::EAppMode::GCodeViewer : GUI::GUI_App::EAppMode::Editor);
        GUI::GUI_App* gui = new GUI::GUI_App();
        //if (gui->get_app_mode() != GUI::GUI_App::EAppMode::GCodeViewer) {
            // G-code viewer is currently not performing instance check, a new G-code viewer is started every time.
            bool gui_single_instance_setting = gui->app_config->get("app", "single_instance") == "true";
            // A command line's run reports its own exit code, so it keeps a window of its own.
            if (Slic3r::instance_check(params.argc, params.argv, gui_single_instance_setting, !params.mcp.run_file.empty())) {
                //TODO: do we have delete gui and other stuff?
                return -1;
            }
        //}

//      gui->autosave = m_config.opt_string("autosave");
        GUI::GUI_App::SetInstance(gui);
        gui->init_params = &params;
#ifdef __APPLE__
        register_mac_deep_link_handler();
#endif

        int result = 0;
#ifdef _WIN32
        // wxEntry(char**) decodes argv[0] with the ANSI code page, so a non-ASCII install path needs the UTF-16 overload.
        std::wstring app_name = boost::nowide::widen(params.argv[0]);
        int          argc     = 1;
        wchar_t     *argv[]   = { app_name.data(), nullptr };
        result = wxEntry(argc, argv);
#else
        if (params.argc > 1) {
            // STUDIO-273 wxWidgets report error when opening some files with specific names
            // wxWidgets does not handle parameters, so intercept parameters here, only keep the app name
            int                 argc = 1;
            std::vector<char *> argv;
            argv.push_back(params.argv[0]);
            result = wxEntry(argc, argv.data());
        } else {
            result = wxEntry(params.argc, params.argv);
        }
#endif
        // A --run file reports its outcome as the process exit code.
        if (const int run_code = Mcp::launch_exit_code(); run_code >= 0)
            return run_code;
        return result;
    } catch (const Slic3r::Exception &ex) {
        // A log sink that cannot write throws out of the record pump, whose destructor is
        // noexcept, so reporting the failure must not depend on logging: without the guard a
        // broken log file turns this error path into std::terminate and no message is shown.
        try { BOOST_LOG_TRIVIAL(error) << ex.what() << std::endl; } catch (...) {}
        wxMessageBox(boost::nowide::widen(ex.what()), _L("Orca Slicer GUI initialization failed"), wxICON_STOP);
    } catch (const std::exception &ex) {
        try { BOOST_LOG_TRIVIAL(error) << ex.what() << std::endl; } catch (...) {}
        wxMessageBox(format_wxstr(_L("Fatal error, exception: %1%"), ex.what()), _L("Orca Slicer GUI initialization failed"), wxICON_STOP);
    }
    // error
    return 1;
}
}
}
