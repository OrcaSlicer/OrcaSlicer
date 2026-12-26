#include "slic3r/GUI/CAD/CadmpegImport.hpp"

#include "libslic3r/CAD/GeometryEngine.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <TopoDS_Shape.hxx>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/process.hpp>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

std::string cadmpeg_executable()
{
    boost::filesystem::path exe;
    if (const char* env = std::getenv("ORCA_CADMPEG"); env && *env)
        exe = env;
    else
        exe = boost::process::search_path("cadmpeg");
    return (!exe.empty() && boost::filesystem::exists(exe)) ? exe.string() : std::string();
}

std::vector<TopoDS_Shape> read_cad_solids(const std::string& path, std::string& err, std::string* warnings)
{
    namespace fs = boost::filesystem;
    namespace bp = boost::process;
    const std::string ext = boost::algorithm::to_lower_copy(fs::path(path).extension().string());
    if (ext == ".step" || ext == ".stp" || ext.empty())
        return GeometryEngine::read_step_solids(path, err);

    err.clear();
    const fs::path exe = cadmpeg_executable();
    if (exe.empty()) {
        err = _u8L("Reading this CAD format needs the cadmpeg tool (github.com/cadmpeg/cadmpeg): install it so that `cadmpeg` is on PATH, or set ORCA_CADMPEG to its full path");
        return {};
    }
    const fs::path tmp  = fs::temp_directory_path() / fs::unique_path("orca-cadmpeg-%%%%-%%%%");
    const fs::path step = tmp.string() + ".step";
    const fs::path log  = tmp.string() + ".log";
    int code = -1;
    try {
        bp::child c(exe, "convert", path, "-o", step.string(), (bp::std_out & bp::std_err) > log.string());
        if (!c.wait_for(std::chrono::minutes(5))) { c.terminate(); err = _u8L("cadmpeg took longer than 5 minutes"); }
        else code = c.exit_code();
    } catch (const std::exception& e) {
        err = e.what();
    }
    std::vector<TopoDS_Shape> out;
    if (err.empty()) {
        if (code == 0 && fs::exists(step)) {
            out = GeometryEngine::read_step_solids(step.string(), err);
            if (warnings) {
                int n = 0;
                std::string line;
                std::ifstream in(log.string());
                while (std::getline(in, line)) if (line.rfind("  [warning", 0) == 0) ++n;
                if (n > 0) *warnings = std::to_string(n);
            }
        } else {
            // cadmpeg says what it could not decode (unsupported format/version, failed validation): pass its last lines on.
            std::string tail, line;
            std::ifstream in(log.string());
            while (std::getline(in, line)) { if (!line.empty()) tail = line; }
            err = _u8L("cadmpeg could not convert this file") + (tail.empty() ? std::string() : ": " + tail);
        }
    }
    boost::system::error_code ec;
    fs::remove(step, ec); fs::remove(log, ec);
    return out;
}

}} // namespace Slic3r::GUI
