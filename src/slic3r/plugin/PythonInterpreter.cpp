#include "PythonInterpreter.hpp"
#include "GeneratedConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "PluginAuditManager.hpp"
#include "PythonPluginBridge.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <exception>
#include <pytypedefs.h>
#include <pybind11/pybind11.h>

#include <pybind11/embed.h>
#include <pybind11/eval.h>

#include <boost/log/trivial.hpp>
#include <boost/filesystem.hpp>
#include <boost/dll/runtime_symbol_info.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <slic3r/Utils/BoostProcessCompat.hpp>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <ios>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <string>
#include <vector>
#include <pybind11/cast.h>
#include <pybind11/pytypes.h>
#include <Python.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Slic3r {

#ifdef _WIN32
static const auto s_dll_shutdown_in_progress = reinterpret_cast<BOOLEAN(NTAPI*)()>(
    ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress"));
#endif

thread_local PythonInterpreter* PythonRuntimeLease::s_owner = nullptr;
thread_local unsigned int      PythonRuntimeLease::s_depth = 0;

PythonRuntimeLease::PythonRuntimeLease(PythonInterpreter& interpreter)
{
    // Statics destroyed before the interpreter can still ask for a lease to release their Python objects.
    if (PythonInterpreter::process_exiting())
        return;

    if (s_owner == &interpreter) {
        m_interpreter = &interpreter;
        ++s_depth;
        return;
    }

    m_lock = std::shared_lock<std::shared_timed_mutex>(interpreter.m_runtime_mutex);
    if (!interpreter.m_initialized.load(std::memory_order_acquire)) {
        m_lock.unlock();
        return;
    }

    m_interpreter = &interpreter;
    s_owner       = &interpreter;
    s_depth       = 1;
}

PythonRuntimeLease::PythonRuntimeLease(PythonRuntimeLease&& other) noexcept
    : m_interpreter(other.m_interpreter), m_lock(std::move(other.m_lock))
{
    other.m_interpreter = nullptr;
}

PythonRuntimeLease& PythonRuntimeLease::operator=(PythonRuntimeLease&& other) noexcept
{
    if (this != &other) {
        release();
        m_lock         = std::move(other.m_lock);
        m_interpreter  = other.m_interpreter;
        other.m_interpreter = nullptr;
    }
    return *this;
}

void PythonRuntimeLease::release()
{
    if (!m_interpreter)
        return;

    if (s_owner == m_interpreter && s_depth > 0) {
        --s_depth;
        if (s_depth == 0)
            s_owner = nullptr;
    }
    m_interpreter = nullptr;
}

PythonRuntimeLease::~PythonRuntimeLease()
{
    release();
}

namespace {
std::mutex  python_log_mutex;
std::string python_log_path;

// This sink never calls Python: even sys.stderr and traceback functions may be plugin-controlled.
void write_python_exception(const std::string& text)
{
    {
        std::lock_guard<std::mutex> lock(python_log_mutex);
        if (!python_log_path.empty()) {
            boost::nowide::ofstream output(python_log_path, std::ios::out | std::ios::app | std::ios::binary);
            if (output)
                output << text << '\n';
        }
    }
    BOOST_LOG_TRIVIAL(error) << text;
}
} // namespace

void log_python_exception_keep(pybind11::error_already_set& err)
{
    // The GIL may already be released here: the macro's gil_scoped_acquire is a
    // local destroyed by stack unwinding before this catch runs. Touching Python
    // state below needs the GIL. PyGILState_Ensure is reentrant — harmless if held.
    PythonGILState gil;
    if (!gil)
        return;

    ScopedPluginAuditReporting reporting;
    // pybind11 lazily formats what(), which can call plugin-defined exception methods. Cache it
    // while the caller's audit context is still active, before the exception is rethrown to C++.
    const std::string fallback = err.what();
    std::string       traceback;
    try {
        namespace py = pybind11;
        py::module_ tb = py::module_::import("traceback");
        py::object lines = tb.attr("format_exception")(err.type(), err.value(), err.trace());
        traceback = py::str("").attr("join")(lines).cast<std::string>();
    } catch (...) {
        // Never format the secondary exception: it may itself execute plugin code.
    }
    write_python_exception(traceback.empty() ? fallback : traceback);
}

namespace {

std::string format_python_error(PyObject* ptype, PyObject* pvalue, PyObject* ptraceback)
{
    std::string result;

    if (ptype) {
        PyObject* type_name = PyObject_GetAttrString(ptype, "__name__");
        if (type_name) {
            const char* s = PyUnicode_AsUTF8(type_name);
            if (s) result += s;
            else PyErr_Clear();
            Py_DECREF(type_name);
        } else {
            PyErr_Clear();
        }
    }

    if (pvalue) {
        if (!result.empty()) result += ": ";
        PyObject* s = PyObject_Str(pvalue);
        if (s) {
            const char* cstr = PyUnicode_AsUTF8(s);
            if (cstr) result += cstr;
            else {
                PyErr_Clear();
                result += "<exception message unavailable>";
            }
            Py_DECREF(s);
        } else {
            PyErr_Clear();
            result += "<exception message unavailable>";
        }
    }

    if (ptraceback) {
        result += "\nTraceback (most recent call last):";
        PyTracebackObject* tb = reinterpret_cast<PyTracebackObject*>(ptraceback);
        while (tb) {
            PyFrameObject* frame = tb->tb_frame;
            int line = PyFrame_GetLineNumber(frame);
            PyCodeObject* code = PyFrame_GetCode(frame); // returns a NEW strong reference; must be released
            const char* filename = code ? PyUnicode_AsUTF8(code->co_filename) : nullptr;
            const char* funcname = code ? PyUnicode_AsUTF8(code->co_name) : nullptr;
            result += "\n  File \"" + std::string(filename ? filename : "?") +
                      "\", line " + std::to_string(line) +
                      ", in " + std::string(funcname ? funcname : "?");
            Py_XDECREF(code);
            tb = tb->tb_next;
        }
    }

    return result;
}

#ifdef _WIN32
constexpr const char* PYTHON_DLL       = "python312.dll";
constexpr const char* PYTHON_DEBUG_DLL = "python312_d.dll";
#else
constexpr const char* PYTHON_STDLIB_DIR = "python3.12";
constexpr const char* PYTHON_EXECUTABLE = "python3.12";
#endif

std::string executable_name(const char* base)
{
#ifdef _WIN32
    return std::string(base) + ".exe";
#else
    return base;
#endif
}

// Counts a plugin's module import from its start until its modules are recorded.
struct ScopedPluginImport
{
    std::atomic<int>& count;
    explicit ScopedPluginImport(std::atomic<int>& count) : count(count) { ++count; }
    ~ScopedPluginImport() { --count; }
    ScopedPluginImport(const ScopedPluginImport&)            = delete;
    ScopedPluginImport& operator=(const ScopedPluginImport&) = delete;
};

// The plain Win32 APIs refuse paths at MAX_PATH (260) unless long paths are enabled;
// extended_path() is what reaches past it. Off Windows there is no such limit.
bool fits_plain_windows_path(const boost::filesystem::path& path)
{
#ifdef _WIN32
    constexpr std::size_t kLegacyWindowsPathLimit = 260;
    return path.wstring().size() < kLegacyWindowsPathLimit;
#else
    (void) path;
    return true;
#endif
}

// True when `directory` can be listed through its plain spelling and every entry file the finder
// would probe for `stem` also fits there: "<stem>.py" or a compiled "<stem>.<tag>.pyd"/".so".
// A namespace package has none of them, so being able to list the directory is all its import
// needs.
bool plain_path_reaches_entry_files(const boost::filesystem::path& directory, const std::string& stem)
{
    namespace fs = boost::filesystem;

    const std::string leaf = stem + ".";
    boost::system::error_code ec;
    fs::directory_iterator it(directory, ec);
    const fs::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        const fs::path&   candidate = it->path();
        const std::string filename  = candidate.filename().string();
        if (filename.compare(0, leaf.size(), leaf) != 0)
            continue;

        const std::string ext = candidate.extension().string();
        if (ext != ".py" && ext != ".pyd" && ext != ".so" && ext != ".dll")
            continue;
        if (!fits_plain_windows_path(candidate))
            return false;
    }

    // An unreadable directory cannot be probed; the extended-length form may still reach it.
    return !ec;
}

// True when the plain spelling of the sys.path entry `dir` reaches everything the import of
// `pkg_name` needs. A directory below the legacy Windows MAX_PATH can still hold package files
// above it, and the finder then silently treats the package as a namespace package: an
// unreachable __init__.py reads exactly like a missing one. The probes here therefore check the
// entry files themselves, so a namespace package and a compiled-only package keep the plain
// spelling, while any entry file past the limit gets the extended-length form, which imports it
// just as well.
bool module_entry_reachable(const boost::filesystem::path& dir, const std::string& pkg_name)
{
    namespace fs = boost::filesystem;

    fs::path    relative;
    std::string component;
    for (const char ch : pkg_name) {
        if (ch == '.') {
            relative /= component;
            component.clear();
        } else {
            component += ch;
        }
    }
    if (component.empty())
        return false;
    relative /= component;

    const fs::path entry = dir / relative;

    boost::system::error_code ec;
    if (fs::is_directory(entry, ec))
        return plain_path_reaches_entry_files(entry, "__init__");

    // Boost reports a missing path through ec too (ENOENT, or on Windows ERROR_FILE_NOT_FOUND /
    // ERROR_PATH_NOT_FOUND), so the code alone cannot tell the single-module layout from a path
    // past MAX_PATH. The length can: a fitting absent entry is a module that lives next to it,
    // while one that does not fit cannot be probed plainly and takes the extended-length form.
    if (!fits_plain_windows_path(entry))
        return false;

    // A single module: <pkg>.py or a compiled <pkg>.<tag>.pyd/.so next to the package path.
    const fs::path parent = relative.parent_path().empty() ? dir : dir / relative.parent_path();
    return plain_path_reaches_entry_files(parent, relative.filename().string());
}

bool add_sys_path_entry(const boost::filesystem::path& path, std::string& error, bool* inserted = nullptr)
{
    if (inserted)
        *inserted = false;

    PyObject* sys_path = PySys_GetObject("path");
    if (!sys_path || !PyList_Check(sys_path)) {
        error = "Python sys.path is not available";
        return false;
    }

    const std::string path_str = path.string();
    PyObjectPtr py_path(PyUnicode_DecodeFSDefault(path_str.c_str()));
    if (!py_path) {
        error = "Failed to decode path for Python sys.path: " + path_str;
        PyErr_Clear();
        return false;
    }

    const int contains = PySequence_Contains(sys_path, py_path.get());
    if (contains == 1)
        return true;
    if (contains < 0)
        PyErr_Clear();

    if (PyList_Insert(sys_path, 0, py_path.get()) != 0) {
        error = "Failed to add path to Python sys.path: " + path_str;
        PyErr_Clear();
        return false;
    }

    if (inserted)
        *inserted = true;

    return true;
}

void log_python_stream(PyObject* sys, const char* name)
{
    PyObject* stream = PyObject_GetAttrString(sys, name);
    if (!stream) {
        PyErr_Clear();
        BOOST_LOG_TRIVIAL(info) << "Python shutdown: sys." << name << " is not set";
        return;
    }

    PyObject* original        = nullptr;
    std::string original_name = std::string("__") + name + "__";
    original                  = PyObject_GetAttrString(sys, original_name.c_str());
    if (!original)
        PyErr_Clear();

    BOOST_LOG_TRIVIAL(info) << "Python shutdown: sys." << name << " type=" << Py_TYPE(stream)->tp_name << " ptr=" << stream
                            << " original_ptr=" << original << " is_original=" << (stream == original);

    Py_XDECREF(original);
    Py_DECREF(stream);
}

void restore_python_stream(PyObject* sys, const char* name)
{
    std::string original_name = std::string("__") + name + "__";
    PyObject* original        = PyObject_GetAttrString(sys, original_name.c_str());
    if (!original) {
        PyErr_Clear();
        original = Py_NewRef(Py_None);
    }

    if (PyObject_SetAttrString(sys, name, original) < 0) {
        PyErr_Clear();
        BOOST_LOG_TRIVIAL(warning) << "Python shutdown: failed to restore sys." << name;
    } else {
        BOOST_LOG_TRIVIAL(info) << "Python shutdown: restored sys." << name << " to type=" << Py_TYPE(original)->tp_name
                                << " ptr=" << original;
    }

    Py_DECREF(original);
}

// CPython 3.12's cache writer opens a temporary path and then wraps the resulting descriptor in
// FileIO. The second open audit event carries only the descriptor, so it cannot be attributed to
// the path that was already checked. Keep the path-based checks and atomic rename, but write and
// close the descriptor directly instead of requesting a broad descriptor-open permission.
void install_python_cache_writer()
{
    try {
        namespace py = pybind11;
        py::module_ bootstrap = py::module_::import("_frozen_importlib_external");
        py::dict globals;
        py::object os = bootstrap.attr("_os");
        globals["_os"] = os;
        if (py::hasattr(os, "O_BINARY"))
            globals["_binary_flag"] = os.attr("O_BINARY");
        else
            globals["_binary_flag"] = 0;
        py::exec(R"PY(
def _orca_write_atomic(path, data, mode=0o666):
    path_tmp = f'{path}.{id(path)}'
    flags = _os.O_EXCL | _os.O_CREAT | _os.O_WRONLY | _binary_flag
    fd = _os.open(path_tmp, flags, mode & 0o666)
    try:
        try:
            bytes_written = _os.write(fd, data)
        finally:
            _os.close(fd)
        if bytes_written != len(data):
            raise OSError("os.write() didn't write the full pyc file")
        _os.replace(path_tmp, path)
    except OSError:
        try:
            _os.unlink(path_tmp)
        except OSError:
            pass
        raise
)PY", globals);
        bootstrap.attr("_write_atomic") = globals["_orca_write_atomic"];
    } catch (const pybind11::error_already_set& error) {
        BOOST_LOG_TRIVIAL(warning) << "Failed to install Python bytecode cache writer: " << error.what();
    }
}

// Tee Python sys.stderr to <data_dir>/log/python_*.log so plugin errors are
// persisted. Uncaught exceptions in plugin-spawned threads never cross the
// pybind11 boundary back into C++ — CPython's default threading.excepthook
// prints them to sys.stderr and lets the thread die — so capturing stderr is
// the one place all of them can be observed.
void install_python_stderr_redirect()
{
    // Mirror the session filename convention from GUI_App: python_<weekday>_<mon>_<day>_<HH>_<MM>_<SS>_<pid>.log
    std::time_t t = std::time(nullptr);
    std::tm* now  = std::localtime(&t);
    std::ostringstream name;
    name << std::put_time(now, "python_%a_%b_%d_%H_%M_%S_") << get_current_pid() << ".log";
    const std::string log_path = (boost::filesystem::path(data_dir()) / "log" / name.str()).generic_string();
    {
        std::lock_guard<std::mutex> lock(python_log_mutex);
        python_log_path = log_path;
    }

    const std::string redirect_script =
        "import io, os, sys, threading\n"
        "_ORCA_PYTHON_LOG = \"" + log_path + "\"\n"
        + std::string(R"REDIRECT_SCRIPT(
class _OrcaTeeStderr(io.TextIOBase):
    def __init__(self, original, path):
        self._original = original
        self._path = path
        self._lock = threading.Lock()
    def writable(self):
        return True
    def write(self, s):
        try:
            if self._original is not None:
                self._original.write(s)
        except Exception:
            pass
        try:
            with self._lock, open(self._path, "a", encoding="utf-8", errors="replace") as f:
                f.write(s)
        except Exception:
            pass
        return len(s)
    def flush(self):
        try:
            if self._original is not None:
                self._original.flush()
        except Exception:
            pass

os.makedirs(os.path.dirname(_ORCA_PYTHON_LOG), exist_ok=True)
sys.stderr = _OrcaTeeStderr(sys.__stderr__, _ORCA_PYTHON_LOG)
del _OrcaTeeStderr
)REDIRECT_SCRIPT");

    if (PyRun_SimpleString(redirect_script.c_str()) != 0) {
        PyErr_Clear();
        BOOST_LOG_TRIVIAL(warning) << "Failed to install Python stderr redirect to " << log_path;
    } else {
        BOOST_LOG_TRIVIAL(info) << "Python stderr redirected to " << log_path;
    }
}

void log_and_restore_python_stdio()
{
    PyObject* sys = PyImport_ImportModule("sys");
    if (!sys) {
        PyErr_Clear();
        BOOST_LOG_TRIVIAL(warning) << "Python shutdown: failed to import sys for stdio diagnostics";
        return;
    }

    log_python_stream(sys, "stdout");
    log_python_stream(sys, "stderr");
    restore_python_stream(sys, "stdout");
    restore_python_stream(sys, "stderr");

    Py_DECREF(sys);
}

bool valid_python_home(const boost::filesystem::path& candidate)
{
#ifdef _WIN32
    return boost::filesystem::exists(candidate / "Lib" / "encodings") &&
           (boost::filesystem::exists(candidate / PYTHON_DLL) || boost::filesystem::exists(candidate / PYTHON_DEBUG_DLL));
#else
    return boost::filesystem::exists(candidate / "lib" / PYTHON_STDLIB_DIR / "encodings");
#endif
}

boost::filesystem::path find_bundled_python_home()
{
    namespace fs = boost::filesystem;

#ifdef __APPLE__
    fs::path bundle_python = fs::path(resources_dir()).parent_path() / "MacOS" / "python";
    if (valid_python_home(bundle_python))
        return bundle_python;
#elif !defined(_WIN32)
    fs::path linux_python = fs::path(resources_dir()).parent_path() / "lib" / "python";
    if (valid_python_home(linux_python))
        return linux_python;
#endif

    // Next to the executable: the Windows install layout, and the runtime copied
    // beside every platform's unit-test binary (tests/slic3rutils/CMakeLists.txt).
    // The CI test runner only receives the build/tests tree, so the candidates
    // below -- all of which point into the deps or install trees -- never resolve
    // there.
    fs::path exe_python = boost::dll::program_location().parent_path() / "python";
    if (valid_python_home(exe_python))
        return exe_python;

    fs::path configured_python = ORCA_BUNDLED_PYTHON_ROOT;
    if (!configured_python.empty() && valid_python_home(configured_python))
        return configured_python;

    const char* prefix_path = std::getenv("CMAKE_PREFIX_PATH");
    if (prefix_path && std::strlen(prefix_path) > 0) {
        fs::path libpython = fs::path(prefix_path) / "libpython";
        if (valid_python_home(libpython))
            return libpython;
    }

    fs::path res_python = fs::path(resources_dir()) / "python";
    if (valid_python_home(res_python))
        return res_python;

#ifndef _WIN32
    fs::path data_python = fs::path(data_dir()) / "python";
    if (valid_python_home(data_python))
        return data_python;
#endif

    return {};
}

boost::filesystem::path find_python_executable(const boost::filesystem::path& python_home)
{
    namespace fs = boost::filesystem;

#ifdef _WIN32
    const std::vector<fs::path> candidates = {
        python_home / "python.exe",
        python_home / "python_d.exe",
    };
#else
    const std::vector<fs::path> candidates = {
        python_home / "bin" / PYTHON_EXECUTABLE,
        python_home / "bin" / "python3",
        python_home / "bin" / "python",
    };
#endif

    for (const fs::path& candidate : candidates) {
        if (fs::exists(candidate) && fs::is_regular_file(candidate))
            return candidate;
    }

    return {};
}

} // namespace

std::string PythonInterpreter::python_abi_tag()
{
    return std::string("cp") + std::to_string(PY_MAJOR_VERSION) + std::to_string(PY_MINOR_VERSION);
}

PythonInterpreter& PythonInterpreter::instance()
{
    static PythonInterpreter inst;
    return inst;
}

std::string PythonInterpreter::shared_packages_dir()
{
    return (boost::filesystem::path(data_dir()) / "python" / "packages" / PythonInterpreter::python_abi_tag()).string();
}

std::string PythonInterpreter::bundled_python_executable()
{
    const boost::filesystem::path python_home = find_bundled_python_home();
    if (python_home.empty())
        return {};

    const boost::filesystem::path executable = find_python_executable(python_home);
    return executable.empty() ? std::string{} : executable.string();
}

std::string PythonInterpreter::bundled_uv_path()
{
    namespace fs = boost::filesystem;

    // The error_code overloads treat an uninspectable path (e.g. an unrecognized Windows volume) as absent.
    boost::system::error_code ec;
    const fs::path configured_uv = ORCA_BUNDLED_UV_EXECUTABLE;
    if (!configured_uv.empty() && fs::is_regular_file(configured_uv, ec))
        return configured_uv.string();

    // <binary dir>/tools/uv covers the macOS bundle (Contents/MacOS/tools/uv)
    // and build-tree runs; <resources>/tools/uv covers the install() and
    // AppImage layouts.
    const std::string uv_exe               = executable_name("uv");
    const std::vector<fs::path> candidates = {
        fs::path(resources_dir()) / "tools" / "uv" / uv_exe,
        boost::dll::program_location().parent_path() / "tools" / "uv" / uv_exe,
    };

    for (const fs::path& candidate : candidates) {
        if (fs::is_regular_file(candidate, ec))
            return candidate.string();
    }

    return {};
}

bool PythonInterpreter::run_uv(const std::vector<std::string>& args, std::chrono::seconds timeout, std::string& error)
{
    error.clear();

    const std::string uv_path = bundled_uv_path();
    if (uv_path.empty()) {
        error = "Bundled uv executable not found. Python package installation is unavailable.";
        return false;
    }

    try {
        namespace process = boost::process;

        process::ipstream std_err;
#ifdef _WIN32
        // boost::process' narrow overload spawns through CreateProcessA, which interprets the
        // executable and arguments in the active ANSI codepage. The uv path and every argument
        // here are UTF-8 (boost::nowide::nowide_filesystem makes path::string() UTF-8), so hand
        // Boost UTF-16 strings and let it spawn through CreateProcessW instead.
        const std::wstring        uv_path_wide = boost::nowide::widen(uv_path);
        std::vector<std::wstring> args_wide;
        args_wide.reserve(args.size());
        for (const std::string& arg : args)
            args_wide.emplace_back(boost::nowide::widen(arg));
#endif
        process::child child(
#ifdef _WIN32
            uv_path_wide, process::args(args_wide),
#else
            uv_path, process::args(args),
#endif
#ifdef _WIN32
            // uv.exe (and the python.exe it spawns) are console-subsystem programs.
            // OrcaSlicer is a GUI app with no console of its own, so without this flag
            // Windows allocates a fresh console window for the child that flashes on
            // screen during startup plugin loading. Matches ProcessRunner/MediaPlayCtrl.
            process::windows::create_no_window,
#endif
            process::std_err > std_err);

        std::string err_output;
        std::thread stderr_reader([&std_err, &err_output]() {
            std::string line;
            while (std::getline(std_err, line)) {
                err_output += line + '\n';
            }
        });

        // NOTE: we poll child.running() instead of calling child.wait_for().
        // On macOS (which lacks sigtimedwait) boost.process v1 implements the
        // timed waits with a sigwait()-based fallback that deadlocks inside a
        // multi-threaded process: SIGCHLD is delivered to an arbitrary thread
        // and consumed by an async handler, so the worker thread's sigwait()
        // never returns and the timeout never fires — the plugin load hangs
        // forever (the "Loading" status never clears). child.running() uses
        // waitpid(WNOHANG), which behaves correctly on every platform.
        // (boost.process v2, in Boost >= 1.86, implements timed waits via Asio
        // and is unaffected — revisit this when the bundled Boost is upgraded.)
        const auto deadline = std::chrono::steady_clock::now() + timeout;

        std::error_code run_ec;
        while (child.running(run_ec)) {
            if (run_ec) {
                stderr_reader.join();
                error = "Failed to query uv process status: " + run_ec.message();
                BOOST_LOG_TRIVIAL(error) << error;
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                std::error_code term_ec;
                child.terminate(term_ec);
                child.wait(term_ec);
                stderr_reader.join();
                error = "uv pip install timed out after " + std::to_string(timeout.count()) + "s";
                BOOST_LOG_TRIVIAL(error) << error;
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        stderr_reader.join();

        const int exit_code = child.exit_code();
        if (exit_code != 0) {
            if (!err_output.empty())
                error = "uv pip install failed (exit code " + std::to_string(exit_code) + "): " + err_output;
            else
                error = "uv pip install failed with exit code " + std::to_string(exit_code);
            BOOST_LOG_TRIVIAL(error) << error;
            return false;
        }

        return true;
    } catch (const std::exception& ex) {
        error = std::string("Failed to run uv: ") + ex.what();
        BOOST_LOG_TRIVIAL(error) << error;
        return false;
    }
}

bool PythonInterpreter::initialize()
{
    std::unique_lock<std::shared_timed_mutex> runtime_lock(m_runtime_mutex);
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }

    m_last_error.clear();
    m_plugin_path_users.clear();
    m_plugin_path_owned.clear();
    m_plugin_module_users.clear();
    m_plugin_module_owned.clear();

    try {
        // Set Python home to the bundled Python installation
        // This is critical for finding the standard library (encodings module, etc.)

        namespace fs = boost::filesystem;
        const std::string python_home = find_bundled_python_home().string();

        if (python_home.empty()) {
            m_last_error = "Could not locate bundled Python installation";
            BOOST_LOG_TRIVIAL(error) << "Could not locate bundled Python installation";
            BOOST_LOG_TRIVIAL(error) << "Configured bundled Python root: " << ORCA_BUNDLED_PYTHON_ROOT;
#ifdef _WIN32
            BOOST_LOG_TRIVIAL(error) << "Searched next to executable: "
                                     << (boost::dll::program_location().parent_path() / "python").string();
#endif
            BOOST_LOG_TRIVIAL(error) << "Searched in resources_dir: " << resources_dir();
#ifndef _WIN32
            BOOST_LOG_TRIVIAL(error) << "Searched in data_dir: " << data_dir();
#endif
            BOOST_LOG_TRIVIAL(error) << "CMAKE_PREFIX_PATH: "
                                     << (std::getenv("CMAKE_PREFIX_PATH") ? std::getenv("CMAKE_PREFIX_PATH") : "not set");
            return false;
        }

        BOOST_LOG_TRIVIAL(info) << "Found bundled Python home: " << python_home;

// Verify Python standard library directory exists
#ifdef _WIN32
        fs::path python_lib = fs::path(python_home) / "Lib";
#else
        fs::path python_lib = fs::path(python_home) / "lib" / PYTHON_STDLIB_DIR;
#endif
        if (!fs::exists(python_lib)) {
            m_last_error = "Python standard library directory not found at: " + python_lib.string();
            BOOST_LOG_TRIVIAL(error) << "Python standard library directory not found at: " << python_lib.string();
            BOOST_LOG_TRIVIAL(error) << "Please build Python dependencies or check installation";
            return false;
        }

        BOOST_LOG_TRIVIAL(info) << "Python standard library found at: " << python_lib.string();

#ifdef _WIN32
        fs::path python_dll = fs::exists(fs::path(python_home) / PYTHON_DLL) ? fs::path(python_home) / PYTHON_DLL :
                                                                               fs::path(python_home) / PYTHON_DEBUG_DLL;
        if (!fs::exists(python_dll)) {
            m_last_error = "Python DLL not found in: " + python_home;
            BOOST_LOG_TRIVIAL(error) << "Python DLL not found in: " << python_home;
            return false;
        }
        BOOST_LOG_TRIVIAL(info) << "Python DLL found at: " << python_dll.string();
        if (!fs::exists(fs::path(python_home) / "DLLs")) {
            BOOST_LOG_TRIVIAL(warning) << "Python DLLs directory not found at: " << (fs::path(python_home) / "DLLs").string();
        }
#endif

        // Log the exact paths being used for debugging
        BOOST_LOG_TRIVIAL(info) << "Setting Python home to: " << python_home;
        BOOST_LOG_TRIVIAL(info) << "Python 3.12 stdlib path: " << python_lib.string();

        // Verify encodings module exists
        fs::path encodings_path = python_lib / "encodings";
        if (fs::exists(encodings_path)) {
            BOOST_LOG_TRIVIAL(info) << "Encodings module found at: " << encodings_path.string();
        } else {
            BOOST_LOG_TRIVIAL(warning) << "Encodings module NOT found at: " << encodings_path.string();
        }

        BOOST_LOG_TRIVIAL(info) << "Using Python 3.12 PyConfig initialization API";

        // Set Python home - this is the prefix where Python libraries are located
        PyConfig config;
        PyConfig_InitPythonConfig(&config);
        // Do not let the host process's PYTHONPATH or user site-packages override the bundled
        // runtime used by plugins.
        config.use_environment    = 0;
        config.user_site_directory = 0;

        BOOST_LOG_TRIVIAL(debug) << "Calling PyConfig_SetBytesString with home=" << python_home;
        PyStatus status = PyConfig_SetBytesString(&config, &config.home, python_home.c_str());
        if (PyStatus_Exception(status)) {
            m_last_error = status.err_msg ? status.err_msg : "Failed to set Python home";
            BOOST_LOG_TRIVIAL(error) << "Failed to set Python home to: " << python_home << ": " << m_last_error;
            PyConfig_Clear(&config);
            return false;
        }
        BOOST_LOG_TRIVIAL(debug) << "Python home set successfully";

        // Set program name
        status = PyConfig_SetBytesString(&config, &config.program_name, "OrcaSlicer");
        if (PyStatus_Exception(status)) {
            m_last_error = status.err_msg ? status.err_msg : "Failed to set program name";
            BOOST_LOG_TRIVIAL(error) << "Failed to set program name: " << m_last_error;
            PyConfig_Clear(&config);
            return false;
        }
        BOOST_LOG_TRIVIAL(debug) << "Program name set successfully";

        // Keep bytecode out of the Python home. The shipped .pyc files are stale against their
        // sources, so a writable install would rewrite them inside the app (breaking a signed
        // macOS bundle's seal) and a read-only one would recompile them on every launch.
        const std::string pycache_prefix = data_dir() + "/python/pycache";
#ifdef _WIN32
        status = PyConfig_SetString(&config, &config.pycache_prefix, boost::nowide::widen(pycache_prefix).c_str());
#else
        status = PyConfig_SetBytesString(&config, &config.pycache_prefix, pycache_prefix.c_str());
#endif
        if (PyStatus_Exception(status))
            BOOST_LOG_TRIVIAL(warning) << "Failed to set the Python bytecode cache to " << pycache_prefix << ": "
                                       << (status.err_msg ? status.err_msg : "unknown error");

        // Looked up before the interpreter exists: a throw after scoped_interpreter is created would
        // leave it running and make the next initialize() attempt fail with "already running".
        const std::string uv_path = bundled_uv_path();
        if (!uv_path.empty())
            BOOST_LOG_TRIVIAL(info) << "Bundled uv executable found at: " << uv_path;
        else
            BOOST_LOG_TRIVIAL(info) << "Bundled uv executable not found";

        // Use pybind11's scoped_interpreter which properly initializes
        // pybind11 internals for multi-threaded use — raw Py_InitializeFromConfig
        // does not set up thread state tracking that pybind11 requires.
        BOOST_LOG_TRIVIAL(debug) << "Creating py::scoped_interpreter with PyConfig...";
        try {
            m_interpreter = std::make_unique<pybind11::scoped_interpreter>(&config);
        } catch (const std::exception& ex) {
            m_last_error = std::string("Python initialization failed: ") + ex.what();
            BOOST_LOG_TRIVIAL(error) << m_last_error;
            PyConfig_Clear(&config);
            return false;
        }
        // PyConfig is cleared by pybind11's initialize_interpreter() internally.
        BOOST_LOG_TRIVIAL(debug) << "py::scoped_interpreter initialized successfully";

        if (!Py_IsInitialized()) {
            m_last_error = "Python interpreter not initialized";
            BOOST_LOG_TRIVIAL(error) << "Python interpreter not initialized";
            return false;
        }

        // Log Python paths for debugging
        PyObject* sys = PyImport_ImportModule("sys");
        if (sys) {
            PyObject* path = PyObject_GetAttrString(sys, "path");
            if (path) {
                PyObject* path_str = PyObject_Str(path);
                if (path_str) {
                    const char* path_cstr = PyUnicode_AsUTF8(path_str);
                    if (path_cstr) {
                        BOOST_LOG_TRIVIAL(debug) << "Python sys.path: " << path_cstr;
                    }
                    Py_DECREF(path_str);
                }
                Py_DECREF(path);
            }
            Py_DECREF(sys);
        }

        BOOST_LOG_TRIVIAL(info) << "Python " << Py_GetVersion() << " initialized successfully";

        const fs::path shared_packages = shared_packages_dir();
        boost::system::error_code ec;
        fs::create_directories(shared_packages, ec);
        if (ec) {
            BOOST_LOG_TRIVIAL(warning) << "Failed to create Python shared package directory: " << shared_packages.string() << ": "
                                       << ec.message();
        } else {
            std::string path_error;
            if (add_sys_path_entry(shared_packages, path_error))
                BOOST_LOG_TRIVIAL(info) << "Added Python shared package directory to sys.path: " << shared_packages.string();
            else
                BOOST_LOG_TRIVIAL(warning) << path_error;
        }

        PluginAuditManager::instance().install_hook();

        // Preserve bytecode caching without granting descriptor-only open events to plugins.
        install_python_cache_writer();

        // Persist Python stderr (plugin tracebacks, including uncaught
        // background-thread exceptions) to <data_dir>/log/python_*.log.
        install_python_stderr_redirect();

        // Attribute plugin-spawned Python threads to the plugin/capability that created them.
        // Must run while the GIL is still held here, after the audit hook is in place and
        // before the GIL is released below.
        install_python_thread_audit_shim();

        // Release the GIL so other threads can acquire it via PyGILState_Ensure.
        // Without this, calls from background threads will block trying to acquire the GIL.
        m_main_thread_state = PyEval_SaveThread();
        m_initialized.store(true, std::memory_order_release);
        BOOST_LOG_TRIVIAL(debug) << "Main thread released Python GIL after initialization";
        return true;

    } catch (const std::exception& ex) {
        m_last_error = std::string("Exception initializing Python: ") + ex.what();
        BOOST_LOG_TRIVIAL(error) << "Exception initializing Python: " << ex.what();
        return false;
    }
}

PythonInterpreter::~PythonInterpreter()
{
    if (process_exiting())
        abandon();
    else
        shutdown();
}

bool PythonInterpreter::process_exiting()
{
#ifdef _WIN32
    return s_dll_shutdown_in_progress != nullptr && s_dll_shutdown_in_progress();
#else
    return false;
#endif
}

void PythonInterpreter::shutdown()
{
    // Checked before waiting for the lock too, so a second call after abandon() returns at once.
    if (!m_initialized.load(std::memory_order_acquire))
        return;

    // A plugin call that never returns keeps its runtime lease, and Py_Finalize joins every
    // non-daemon thread, so either would keep a closing app alive. Both are waited for briefly.
    constexpr auto wait = std::chrono::seconds(3);

    std::unique_lock<std::shared_timed_mutex> runtime_lock(m_runtime_mutex, std::defer_lock);
    if (!runtime_lock.try_lock_for(wait)) {
        // The GIL is not taken back here: the stuck call may be holding it, and nothing on this
        // thread runs Python after this point.
        BOOST_LOG_TRIVIAL(warning) << "Python interpreter left unfinalized: a plugin call is still running";
        abandon();
        return;
    }
    if (!m_initialized.load(std::memory_order_acquire))
        return;

    BOOST_LOG_TRIVIAL(info) << "Python interpreter shutdown enter";

    // Reacquire the GIL using the saved thread state before finalizing.
    if (m_main_thread_state) {
        BOOST_LOG_TRIVIAL(debug) << "Restoring Python main thread state before shutdown";
        PyEval_RestoreThread(m_main_thread_state);
        m_main_thread_state = nullptr;
    }

    // Before the stdio tee is torn down, so tracebacks from threads still ending reach the log.
    if (const int running = join_non_daemon_threads(wait); running > 0) {
        // The GIL stays with this thread, so anything released during process exit still holds it.
        BOOST_LOG_TRIVIAL(warning) << "Python interpreter left unfinalized: " << running << " non-daemon thread(s) still running";
        abandon();
        return;
    }

    log_and_restore_python_stdio();

    BOOST_LOG_TRIVIAL(info) << "Finalizing Python interpreter";
    m_interpreter.reset();
    BOOST_LOG_TRIVIAL(info) << "Python interpreter finalized";

    m_plugin_path_users.clear();
    m_plugin_path_owned.clear();
    m_plugin_module_users.clear();
    m_plugin_module_owned.clear();
    m_initialized.store(false, std::memory_order_release);
}

void PythonInterpreter::abandon()
{
    // New leases fail from here on. Releasing the scoped_interpreter without destroying it skips
    // Py_Finalize, here and in the static destructor; the process exit ends the interpreter.
    m_initialized.store(false, std::memory_order_release);
    static_cast<void>(m_interpreter.release());
}

int PythonInterpreter::join_non_daemon_threads(std::chrono::milliseconds timeout)
{
    try {
        const pybind11::module_ threading   = pybind11::module_::import("threading");
        const pybind11::object  main_thread = threading.attr("main_thread")();
        const auto              deadline    = std::chrono::steady_clock::now() + timeout;
        const auto              seconds_left = [deadline] {
            return std::chrono::duration<double>(
                       std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero()))
                .count();
        };

        // A hook thread an earlier call gave up on may still be running the hooks. Py_Finalize must
        // not start under it: stopped there, it unwinds through the lambda below and releases
        // Python objects without the GIL. It is waited for and counted like this call's own.
        constexpr const char *hook_thread_name = "orca-threading-atexit";
        for (const pybind11::handle thread : threading.attr("enumerate")()) {
            if (thread.attr("name").cast<std::string>() != hook_thread_name)
                continue;
            thread.attr("join")(seconds_left());
            if (thread.attr("is_alive")().cast<bool>())
                return 1;
        }

        // An idle concurrent.futures worker only ends once the hooks registered with
        // threading._register_atexit() tell it to, which Py_Finalize does before it joins the
        // threads. They run first here, on a daemon thread: a hook joins its workers without a
        // timeout, so one stuck in a task would block the hook, and Py_Finalize, for good.
        pybind11::object hooks;
        if (pybind11::hasattr(threading, "_threading_atexits")) {
            hooks = threading.attr("Thread")(pybind11::arg("target") = pybind11::cpp_function([threading] {
                                                 const pybind11::list calls = threading.attr("_threading_atexits");
                                                 for (pybind11::ssize_t i = calls.size(); i-- > 0;)
                                                     calls[i]();
                                             }),
                                             pybind11::arg("name") = hook_thread_name, pybind11::arg("daemon") = true);
            hooks.attr("start")();
            hooks.attr("join")(seconds_left());
        }

        // Enumerated again after each pass: a thread being joined may start another one.
        for (;;) {
            int seen    = 0;
            int running = 0;
            for (const pybind11::handle thread : threading.attr("enumerate")()) {
                // Threads Python did not start (C++ threads that entered Python) are dummy threads,
                // which are daemon and cannot be joined.
                if (thread.is(main_thread) || thread.attr("daemon").cast<bool>())
                    continue;
                ++seen;
                thread.attr("join")(seconds_left());
                if (thread.attr("is_alive")().cast<bool>())
                    ++running;
            }
            if (seen == 0 || std::chrono::steady_clock::now() >= deadline) {
                // A hook still running would be run again, and waited for, by Py_Finalize.
                if (hooks && hooks.attr("is_alive")().cast<bool>())
                    running = std::max(running, 1);
                return running;
            }
        }
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Could not wait for Python threads: " << ex.what();
        return 0;
    }
}

bool PythonInterpreter::plugin_uses_module(const std::string& name) const
{
    return m_plugin_module_users.count(name) != 0;
}

bool PythonInterpreter::add_plugin_sys_path(const std::string& path, std::string& error)
{
    if (!m_initialized.load(std::memory_order_acquire)) {
        error = "Python interpreter not initialized";
        return false;
    }

    PythonGILState gil;
    if (!gil) {
        error = "Python interpreter is shutting down";
        return false;
    }

    return add_plugin_sys_path_locked(path, error);
}

bool PythonInterpreter::add_plugin_sys_path_locked(const std::string& path, std::string& error)
{
    bool inserted = false;
    if (!add_sys_path_entry(boost::filesystem::path(path), error, &inserted))
        return false;

    auto users = m_plugin_path_users.find(path);
    if (users == m_plugin_path_users.end()) {
        m_plugin_path_owned[path] = inserted;
        m_plugin_path_users.emplace(path, 1);
    } else {
        ++users->second;
    }

    return true;
}

void PythonInterpreter::remove_plugin_sys_paths_locked(const std::vector<std::string>& paths)
{
    PyObject* sys_path = PySys_GetObject("path");
    if (!sys_path || !PyList_Check(sys_path)) {
        PyErr_Clear();
        return;
    }

    for (const std::string& path : paths) {
        auto users = m_plugin_path_users.find(path);
        if (users == m_plugin_path_users.end())
            continue;

        if (--users->second != 0)
            continue;

        const bool owned = m_plugin_path_owned[path];
        m_plugin_path_users.erase(users);
        m_plugin_path_owned.erase(path);
        if (!owned)
            continue;

        PyObjectPtr py_path(PyUnicode_DecodeFSDefault(path.c_str()));
        if (!py_path) {
            PyErr_Clear();
            continue;
        }

        for (Py_ssize_t index = PyList_Size(sys_path) - 1; index >= 0; --index) {
            PyObject* entry = PyList_GetItem(sys_path, index); // borrowed reference
            int         equal = entry ? PyObject_RichCompareBool(entry, py_path.get(), Py_EQ) : 0;
            if (equal == 1 && PySequence_DelItem(sys_path, index) != 0)
                PyErr_Clear();
            else if (equal < 0)
                PyErr_Clear();
        }
    }
}

void PythonInterpreter::record_plugin_modules_locked(const std::string& module_name,
                                                      const std::vector<std::string>& plugin_paths,
                                                      std::vector<std::string>* plugin_modules)
{
    if (!plugin_modules)
        return;

    PyObject* modules = PyImport_GetModuleDict();
    if (!modules)
        return;

    PyObjectPtr names(PyDict_Keys(modules));
    if (!names) {
        PyErr_Clear();
        return;
    }

    const std::string prefix = module_name + ".";
    const auto        path_matches = [](const std::string& file, const std::string& root) {
        namespace fs = boost::filesystem;

        boost::system::error_code ec;
        fs::path                  file_path = fs::weakly_canonical(fs::path(file), ec);
        if (ec) {
            ec.clear();
            file_path = fs::absolute(fs::path(file), ec);
        }
        if (ec)
            return false;

        ec.clear();
        fs::path root_path = fs::weakly_canonical(fs::path(root), ec);
        if (ec) {
            ec.clear();
            root_path = fs::absolute(fs::path(root), ec);
        }
        if (ec)
            return false;

        const std::string file_string = file_path.generic_string();
        std::string       root_string = root_path.generic_string();
        if (root_string.empty())
            return false;
        if (root_string.back() != '/')
            root_string.push_back('/');
        return file_string.compare(0, root_string.size(), root_string) == 0;
    };

    const Py_ssize_t count = PyList_Size(names.get());
    for (Py_ssize_t index = 0; index < count; ++index) {
        PyObject* name_obj = PyList_GetItem(names.get(), index); // borrowed reference
        if (!name_obj || !PyUnicode_Check(name_obj))
            continue;

        const char* name_utf8 = PyUnicode_AsUTF8(name_obj);
        if (!name_utf8) {
            PyErr_Clear();
            continue;
        }

        const std::string name(name_utf8);
        const bool        is_plugin_namespace = name == module_name || name.compare(0, prefix.size(), prefix) == 0;
        bool              is_plugin_path_module = false;
        if (!is_plugin_namespace) {
            PyObject* module = PyDict_GetItem(modules, name_obj); // borrowed reference
            if (!module)
                continue;

            PyObjectPtr file(PyObject_GetAttrString(module, "__file__"));
            if (file && PyUnicode_Check(file.get())) {
                const char* file_utf8 = PyUnicode_AsUTF8(file.get());
                if (file_utf8) {
                    for (const std::string& path : plugin_paths) {
                        if (path_matches(file_utf8, path)) {
                            is_plugin_path_module = true;
                            break;
                        }
                    }
                } else {
                    PyErr_Clear();
                }
            } else {
                PyErr_Clear();
            }

            if (!is_plugin_path_module) {
                PyObjectPtr package_path(PyObject_GetAttrString(module, "__path__"));
                if (package_path) {
                    const Py_ssize_t path_count = PySequence_Size(package_path.get());
                    if (path_count < 0) {
                        PyErr_Clear();
                    } else {
                        for (Py_ssize_t path_index = 0; path_index < path_count && !is_plugin_path_module; ++path_index) {
                            PyObjectPtr path_entry(PySequence_GetItem(package_path.get(), path_index));
                            if (!path_entry) {
                                PyErr_Clear();
                                continue;
                            }
                            if (!PyUnicode_Check(path_entry.get()))
                                continue;
                            const char* path_utf8 = PyUnicode_AsUTF8(path_entry.get());
                            if (!path_utf8) {
                                PyErr_Clear();
                                continue;
                            }
                            for (const std::string& path : plugin_paths) {
                                if (path_matches(path_utf8, path)) {
                                    is_plugin_path_module = true;
                                    break;
                                }
                            }
                        }
                    }
                } else {
                    PyErr_Clear();
                }
            }
        }

        if (!is_plugin_namespace && !is_plugin_path_module)
            continue;

        auto users = m_plugin_module_users.find(name);
        if (users == m_plugin_module_users.end()) {
            m_plugin_module_owned[name] = true;
            m_plugin_module_users.emplace(name, 1);
        } else {
            ++users->second;
        }
        plugin_modules->push_back(name);
    }
}

void PythonInterpreter::remove_plugin_modules_locked(const std::vector<std::string>& plugin_modules)
{
    PyObject* modules = PyImport_GetModuleDict();
    if (!modules)
        return;

    for (const std::string& name : plugin_modules) {
        auto users = m_plugin_module_users.find(name);
        if (users == m_plugin_module_users.end())
            continue;

        if (--users->second != 0)
            continue;

        const bool owned = m_plugin_module_owned[name];
        m_plugin_module_users.erase(users);
        m_plugin_module_owned.erase(name);
        if (owned && PyDict_DelItemString(modules, name.c_str()) != 0)
            PyErr_Clear();
    }
}

void PythonInterpreter::remove_module_tree_locked(const std::string& module_name)
{
    if (module_name.empty())
        return;

    PyObject* modules = PyImport_GetModuleDict();
    if (!modules)
        return;

    PyObjectPtr names(PyDict_Keys(modules));
    if (!names) {
        PyErr_Clear();
        return;
    }

    const std::string prefix = module_name + ".";
    const Py_ssize_t count  = PyList_Size(names.get());
    for (Py_ssize_t index = 0; index < count; ++index) {
        PyObject* name_obj = PyList_GetItem(names.get(), index); // borrowed reference
        if (!name_obj || !PyUnicode_Check(name_obj))
            continue;

        const char* name_utf8 = PyUnicode_AsUTF8(name_obj);
        if (!name_utf8) {
            PyErr_Clear();
            continue;
        }

        const std::string name(name_utf8);
        if (name != module_name && name.compare(0, prefix.size(), prefix) != 0)
            continue;

        if (PyDict_DelItem(modules, name_obj) != 0)
            PyErr_Clear();
    }
}

void PythonInterpreter::unload_module(PyObject*                      module,
                                      const std::string&              module_name,
                                      const std::vector<std::string>& plugin_paths,
                                      const std::vector<std::string>& plugin_modules)
{
    if (!module && plugin_paths.empty() && plugin_modules.empty())
        return;

    if (!m_initialized.load(std::memory_order_acquire))
        return;

    PythonGILState gil;
    if (!gil)
        return;

    remove_plugin_modules_locked(plugin_modules);
    if (plugin_modules.empty())
        remove_module_tree_locked(module_name);
    remove_plugin_sys_paths_locked(plugin_paths);
    Py_XDECREF(module);
}

PyObject* PythonInterpreter::load_module_from_file(const std::string&       file_path,
                                                   std::string&              error,
                                                   std::vector<std::string>* plugin_paths,
                                                   std::vector<std::string>* plugin_modules)
{
    if (!m_initialized.load(std::memory_order_acquire)) {
        error = "Python interpreter not initialized";
        return nullptr;
    }

    namespace fs = boost::filesystem;
    fs::path path(file_path);

    if (!fs::exists(path)) {
        error = "File does not exist: " + file_path;
        return nullptr;
    }

    PythonGILState gil;
    if (!gil) {
        error = "Python interpreter is shutting down";
        return nullptr;
    }

    // Add the directory to sys.path
    fs::path dir_path       = path.parent_path();
    std::string module_name = path.stem().string();

    const std::string dir = dir_path.string();
    if (!add_plugin_sys_path_locked(dir, error))
        return nullptr;
    if (plugin_paths)
        plugin_paths->push_back(dir);

    // Ensure module is re-imported fresh by removing any cached instance.
    remove_module_tree_locked(module_name);

    // Import the module. Until its modules are recorded, a script's run leaves alone a module the import took.
    const ScopedPluginImport importing(m_plugin_imports);
    PyObject* module = PyImport_ImportModule(module_name.c_str());
    // Take the import's error before recording: recording calls into Python and clears errors.
    PyObject *ptype = nullptr, *pvalue = nullptr, *ptraceback = nullptr;
    if (!module)
        PyErr_Fetch(&ptype, &pvalue, &ptraceback);
    record_plugin_modules_locked(module_name, plugin_paths ? *plugin_paths : std::vector<std::string>{}, plugin_modules);
    if (!module) {
        ScopedPluginAuditReporting reporting;
        error = "Failed to import module: " + format_python_error(ptype, pvalue, ptraceback);
        Py_XDECREF(ptype);
        Py_XDECREF(pvalue);
        Py_XDECREF(ptraceback);
        return nullptr;
    }

    return module;
}

PyObject* PythonInterpreter::load_module_from_directory(const std::string& dir_path,
                                                        const std::string& pkg_name,
                                                        std::string&       error,
                                                        std::vector<std::string>* plugin_paths,
                                                        std::vector<std::string>* plugin_modules)
{
    if (!m_initialized.load(std::memory_order_acquire)) {
        error = "Python interpreter not initialized";
        return nullptr;
    }

    namespace fs = boost::filesystem;
    // A wheel cache below the data directory can pass the legacy Windows MAX_PATH, in the
    // directory itself or in the package files below it, where boost::filesystem and the
    // interpreter's finder cannot reach either. The plain spelling is what the plugin then sees as
    // __file__ and sys.path, and what the host compares against the plain plugin root, so it is
    // kept while the entry module is reachable through it; otherwise the extended-length form is
    // used for the probe and for sys.path, and the recorded entry matches what is on it.
    // extended_path() is the identity off Windows.
    fs::path io_dir(dir_path);
    if (!io_dir.empty() && !module_entry_reachable(io_dir, pkg_name))
        io_dir = extended_path(io_dir);

    boost::system::error_code ec;
    if (!fs::is_directory(io_dir, ec) || ec) {
        error = "Directory does not exist: " + dir_path;
        return nullptr;
    }

    PythonGILState gil;
    if (!gil) {
        error = "Python interpreter is shutting down";
        return nullptr;
    }

    const std::string directory = io_dir.string();
    if (!add_plugin_sys_path_locked(directory, error))
        return nullptr;
    if (plugin_paths)
        plugin_paths->push_back(directory);

    remove_module_tree_locked(pkg_name);

    const ScopedPluginImport importing(m_plugin_imports);
    PyObject* module = PyImport_ImportModule(pkg_name.c_str());
    // Take the import's error before recording: recording calls into Python and clears errors.
    PyObject *ptype = nullptr, *pvalue = nullptr, *ptraceback = nullptr;
    if (!module)
        PyErr_Fetch(&ptype, &pvalue, &ptraceback);
    record_plugin_modules_locked(pkg_name, plugin_paths ? *plugin_paths : std::vector<std::string>{}, plugin_modules);
    if (!module) {
        ScopedPluginAuditReporting reporting;
        error = "Failed to import module: " + format_python_error(ptype, pvalue, ptraceback);
        Py_XDECREF(ptype);
        Py_XDECREF(pvalue);
        Py_XDECREF(ptraceback);
        return nullptr;
    }

    return module;
}

} // namespace Slic3r
