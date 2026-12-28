#include "U1Config.hpp"
#include "Workflow.hpp"

#include <boost/nowide/args.hpp>
#include <boost/nowide/convert.hpp>

#include <chrono>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#else
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace {

using Json     = nlohmann::json;
namespace perf = SlicerPerfTest;
namespace path = std::filesystem;

struct Options
{
    path::path   input;
    path::path   output;
    path::path   resources;
    unsigned int runs               = 1;
    unsigned int preprocess_threads = 0;
    unsigned int run_index          = 0;
    bool         worker             = false;
    bool         help               = false;
};

unsigned int bounded_integer(const std::string& text, const std::string& option, bool allow_zero = false)
{
    size_t     consumed = 0;
    const auto value    = std::stoul(text, &consumed);
    if (text.empty() || text.front() == '-' || consumed != text.size() || (!allow_zero && value == 0) || value > 10000)
        throw std::runtime_error("Invalid integer for " + option);
    return static_cast<unsigned int>(value);
}

Options parse_options(int argc, char** argv)
{
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        const auto        value    = [&]() -> std::string {
            if (++index >= argc)
                throw std::runtime_error("Missing value for " + argument);
            return argv[index];
        };
        if (argument == "--help" || argument == "-h")
            options.help = true;
        else if (argument == "--output-dir")
            options.output = path::u8path(value());
        else if (argument == "--resources")
            options.resources = path::u8path(value());
        else if (argument == "--runs")
            options.runs = bounded_integer(value(), argument);
        else if (argument == "--preprocess-threads")
            options.preprocess_threads = bounded_integer(value(), argument, true);
        else if (argument == "--worker")
            options.worker = true;
        else if (argument == "--run-index")
            options.run_index = bounded_integer(value(), argument);
        else if (!argument.empty() && argument.front() == '-')
            throw std::runtime_error("Unknown option: " + argument);
        else if (options.input.empty())
            options.input = path::u8path(argument);
        else
            throw std::runtime_error("Only one input 3MF is accepted");
    }
    if (!options.help && options.input.empty())
        throw std::runtime_error("A 3MF input is required (use --help)");
    return options;
}

path::path executable_path(const char* argument)
{
#ifdef _WIN32
    std::vector<wchar_t> buffer(32768);
    const DWORD          size = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
    if (size && size < buffer.size())
        return path::path(std::wstring(buffer.data(), size));
#elif defined(__linux__)
    std::vector<char> buffer(32768);
    const auto        size = readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (size > 0 && size < static_cast<ssize_t>(buffer.size()))
        return path::u8path(std::string(buffer.data(), size));
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size);
    if (size && _NSGetExecutablePath(buffer.data(), &size) == 0)
        return path::weakly_canonical(path::u8path(buffer.data()));
#endif
    return path::absolute(path::u8path(argument));
}

#ifdef _WIN32
std::wstring quoted_argument(const std::string& utf8)
{
    const auto   text    = boost::nowide::widen(utf8);
    std::wstring result  = L"\"";
    size_t       slashes = 0;
    for (wchar_t character : text) {
        if (character == L'\\') {
            ++slashes;
            continue;
        }
        result.append(slashes * (character == L'\"' ? 2 : 1), L'\\');
        slashes = 0;
        if (character == L'\"')
            result += L'\\';
        result += character;
    }
    result.append(slashes * 2, L'\\');
    result += L'\"';
    return result;
}
#endif

int run_child(const path::path& executable, const std::vector<std::string>& arguments)
{
#ifdef _WIN32
    std::wstring command = quoted_argument(executable.u8string());
    for (const auto& argument : arguments)
        command += L" " + quoted_argument(argument);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        throw std::runtime_error("Cannot start a fresh run; Windows error " + std::to_string(GetLastError()));
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, INFINITE);
    DWORD       code = 1;
    const bool  ok   = wait == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    if (!ok)
        throw std::runtime_error("Cannot wait for fresh run");
    return int(code);
#else
    std::vector<std::string> storage{executable.string()};
    storage.insert(storage.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : storage)
        argv.push_back(argument.data());
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0)
        throw std::runtime_error("Cannot fork a fresh run");
    if (pid == 0) {
        execv(executable.c_str(), argv.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            throw std::runtime_error("Cannot wait for fresh run");
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

path::path create_session(const path::path& requested)
{
    const auto base = requested.empty() ? path::current_path() / "slicer_perf_results" : path::absolute(requested);
    path::create_directories(base);
    const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
    for (unsigned int index = 0; index < 1000; ++index) {
        const auto candidate = base / ("session_" + std::to_string(stamp) + "_" + std::to_string(index));
        if (path::create_directory(candidate))
            return candidate;
    }
    throw std::runtime_error("Cannot create a unique output session");
}

} // namespace

int main(int argc, char** argv)
{
    boost::nowide::args utf8(argc, argv);
    try {
        const auto options = parse_options(argc, argv);
        if (options.help) {
            std::cout << "Usage: slicer_perf_test INPUT.3mf [--output-dir DIR] [--resources DIR] [--runs N]\n"
                         "                        [--preprocess-threads N]\n\n"
                         "Converts non-U1 printer settings to native Snapmaker U1 0.4mm settings in memory,\n"
                         "preserving process/filament settings. Each run is a fresh process. All plates are\n"
                         "attempted; failed plates are logged and skipped. G-code and JSON reports are kept\n"
                         "in a unique session below OUTPUT_DIR (default ./slicer_perf_results).\n"
                         "Native thread defaults are used; an optional preprocessing limit ends before export.\n"
                         "Exit codes: 0 at least one plate exported per run (partial failures are in JSON),\n"
                         "2 setup/report error or a run with no successful plate exports.\n";
            return 0;
        }
        std::string extension = options.input.extension().u8string();
        for (char& character : extension)
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        if (!path::is_regular_file(options.input) || extension != ".3mf")
            throw std::runtime_error("Input must be an existing .3mf file");
        const auto executable = executable_path(argv[0]);
        const auto resources  = perf::resolve_resources(options.resources, executable);
        const auto input      = path::absolute(options.input);
        if (options.worker) {
            if (options.output.empty() || !options.run_index || !path::is_directory(options.output) || !path::is_empty(options.output))
                throw std::runtime_error("Internal worker requires a fresh, empty output directory and a run index");
            perf::WorkflowOptions workflow{input, resources, path::absolute(options.output), options.run_index, options.preprocess_threads};
            const auto            report = perf::run_workflow(workflow);
            perf::write_json(workflow.output / "result.json", report);
            std::cout << "Run " << options.run_index << ": " << report["totals"]["successful_export_ms"] << " ms successful export; "
                      << report["totals"]["skipped_plates"] << " skipped plates\n";
            for (const char* metric : {"peak_commit_bytes", "peak_working_set_bytes"}) {
                std::cout << "  " << metric << ": ";
                if (report["memory"][metric].is_number())
                    std::cout << report["memory"][metric].get<double>() / 1048576. << " MiB\n";
                else
                    std::cout << "unavailable\n";
            }
            return report.contains("error") || report["totals"]["successful_plates"].get<size_t>() == 0 ? 2 : 0;
        }

        const auto session   = create_session(options.output);
        Json       summary   = {{"schema", "SlicerPerfTestSummary-v1"},
                                {"input", input.u8string()},
                                {"resources", resources.u8string()},
                                {"fresh_process_per_run", true},
                                {"runs", Json::array()}};
        int        exit_code = 0;
        bool       partial   = false;
        for (unsigned int index = 1; index <= options.runs; ++index) {
            const auto output = session / ("run_" + std::to_string(index));
            path::create_directory(output);
            std::vector<std::string> arguments{input.u8string(), "--worker",        "--run-index", std::to_string(index),
                                               "--output-dir",   output.u8string(), "--resources", resources.u8string()};
            if (options.preprocess_threads)
                arguments.insert(arguments.end(), {"--preprocess-threads", std::to_string(options.preprocess_threads)});
            Json run = {{"run", index}, {"result_json", (output / "result.json").u8string()}};
            try {
                const int code   = run_child(executable, arguments);
                run["exit_code"] = code;
                if (code)
                    exit_code = 2;
                std::ifstream stream(output / "result.json", std::ios::binary);
                if (!stream)
                    throw std::runtime_error("Child did not write result.json");
                stream >> run["result"];
                partial = partial || run["result"].value("status", "error") == "partial";
            } catch (const std::exception& error) {
                run["error"] = error.what();
                exit_code    = 2;
            }
            summary["runs"].push_back(std::move(run));
            summary["requested_runs"] = options.runs;
            summary["completed_runs"] = summary["runs"].size();
            summary["status"]         = exit_code ? "error" : partial ? "partial" : "complete";
            perf::write_json(session / "runs.json", summary);
        }
        std::cout << "Report: " << (session / "runs.json").u8string() << '\n';
        return exit_code;
    } catch (const std::exception& error) {
        std::cerr << "slicer_perf_test: " << error.what() << '\n';
        return 2;
    }
}
