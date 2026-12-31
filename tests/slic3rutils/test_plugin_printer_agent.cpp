#include <optional>
#include <catch2/catch_all.hpp>

#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/AgentResult.hpp"
#include <cstddef>
#include <slic3r/plugin/PluginManager.hpp>
#include <slic3r/plugin/PythonInterpreter.hpp>
#include <slic3r/plugin/PythonPluginBridge.hpp>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <slic3r/plugin/pluginTypes/printerAgent/PrinterAgentFileRuntime.hpp>
#include <slic3r/plugin/pluginTypes/printerAgent/PrinterAgentPluginCapability.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/PrintRequest.hpp>

#include <nlohmann/json.hpp>
#include <pybind11/embed.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "plugin_test_utils.hpp"
#include <pybind11/pytypes.h>
#include <pybind11/eval.h>
#include <pybind11/gil.h>
#include <pybind11/cast.h>

namespace py = pybind11;
using json   = nlohmann::json;
using namespace Slic3r;

namespace {

// Same idiom as ScopedPluginManager in test_plugin_lifecycle.cpp: the trampolines refuse to call
// into Python unless PythonInterpreter::instance() reports initialized. Only the manager is torn
// down here; the interpreter is finalized once per test process by PythonInterpreterRunEnd in
// slic3rutils_tests_main.cpp.
struct ScopedPluginManager
{
    // Before initialize(): the interpreter creates {data_dir}/python/packages and {data_dir}/log,
    // which would otherwise land in the working directory.
    ScopedDataDir python_data_dir{"plugin-python"};
    bool initialized = PluginManager::instance().initialize();

    ~ScopedPluginManager() { PluginManager::instance().shutdown(); }
};

// The host reaches a printer agent plugin through IPrinterAgent, so the tests do too. The Python
// instance carries the overrides, so it has to outlive every call, as PluginInstanceHandle ensures
// in production.
struct Agent
{
    py::object                     instance;
    std::shared_ptr<IPrinterAgent> agent;

    IPrinterAgent* operator->() const { return agent.get(); }
    IPrinterAgent& operator*() const { return *agent; }
};

Agent make_agent(const std::string& body)
{
    (void) PythonPluginBridge::instance(); // force the embedded module registration into the binary
    py::dict globals;
    globals["orca"] = py::module_::import("orca");

    py::exec("class Agent(orca.printer_agent.PrinterAgentBase):\n"
             "    def get_name(self): return 'agent'\n" + body, globals);
    py::object instance   = globals["Agent"]();
    auto       capability = instance.cast<std::shared_ptr<PluginCapabilityInterface>>();
    capability->set_audit_plugin_key("agent_plugin");
    return {instance, std::dynamic_pointer_cast<IPrinterAgent>(capability)};
}

// One operation per return type and dispatch shape; the rest share their macro.
const std::string OPERATIONS[] = {"get_agent_info", "initialize_error_lookup", "lookup_error", "disconnect_printer",
                                  "start_discovery", "get_user_selected_machine", "supports_upload_directories",
                                  "get_filament_sync_mode", "install_device_cert", "start_local_print", "request_bind_ticket",
                                  "get_printer_web_url", "get_printer_admin_url"};

// What NetworkAgent answers when no printer agent is set.
void check_answers_like_no_agent(IPrinterAgent& agent)
{
    std::string ticket = "untouched";

    CHECK(agent.get_agent_info().id.empty());
    CHECK_NOTHROW(agent.initialize_error_lookup("dev", "model", "en", false));
    CHECK_FALSE(agent.lookup_error(PrinterErrorQuery{}).has_value());
    CHECK(agent.disconnect_printer().native_code == -1);
    CHECK_FALSE(agent.start_discovery(true, false));
    CHECK(agent.get_user_selected_machine().empty());
    CHECK(agent.get_filament_sync_mode() == FilamentSyncMode::none);
    CHECK_FALSE(agent.supports_upload_directories());
    CHECK_NOTHROW(agent.install_device_cert("dev", true));
    CHECK(agent.print(PrintRequest{}, nullptr, nullptr, nullptr).native_code == -1);
    CHECK(agent.request_bind_ticket(&ticket) == -1);
    CHECK(ticket == "untouched");
    CHECK(agent.get_printer_web_url("dev").empty());
    CHECK(agent.get_printer_admin_url("dev").empty());
}

std::string define_all(const std::string& signature_tail, const std::string& statement)
{
    std::string body;
    for (const std::string& operation : OPERATIONS)
        body += "    def " + operation + "(self" + signature_tail + "): " + statement + "\n";
    return body;
}

// A fake main-thread dispatcher for file completions. It only records the callable on the worker;
// tests run_one() on the Catch2 thread, so assertions and callback side effects stay on that thread.
struct Dispatcher
{
    struct State
    {
        std::mutex                         mutex;
        std::condition_variable            cv;
        std::deque<std::function<void()>>  tasks;

        void post(std::function<void()> task)
        {
            std::lock_guard<std::mutex> lock(mutex);
            tasks.push_back(std::move(task));
            cv.notify_all();
        }

        bool wait_for_task(std::chrono::milliseconds timeout = std::chrono::seconds(5))
        {
            std::unique_lock<std::mutex> lock(mutex);
            return cv.wait_for(lock, timeout, [this] { return !tasks.empty(); });
        }

        bool run_one()
        {
            std::function<void()> task;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (tasks.empty())
                    return false;
                task = std::move(tasks.front());
                tasks.pop_front();
            }
            task();
            return true;
        }

        std::size_t size()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return tasks.size();
        }
    };

    std::shared_ptr<State> state = std::make_shared<State>();

    void post(std::function<void()> task) { state->post(std::move(task)); }
    bool wait_for_task(std::chrono::milliseconds timeout = std::chrono::seconds(5)) { return state->wait_for_task(timeout); }
    bool run_one() { return state->run_one(); }
    std::size_t size() { return state->size(); }
};

void set_main_dispatcher(IPrinterAgent& agent, Dispatcher& dispatcher)
{
    const std::shared_ptr<Dispatcher::State> state = dispatcher.state;
    agent.set_queue_on_main_fn([state](std::function<void()> task) { state->post(std::move(task)); });
}

void clear_main_dispatcher(IPrinterAgent& agent)
{
    agent.set_queue_on_main_fn(QueueOnMainFn{});
}

void wait_for_dispatcher(Dispatcher& dispatcher)
{
    bool ready = false;
    {
        py::gil_scoped_release nogil;
        ready = dispatcher.wait_for_task();
    }
    REQUIRE(ready);
}

template <typename T> struct OneShot
{
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    done = false;
    int                     calls = 0;
    T                       value{};

    void set(T next)
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++calls;
        if (!done) {
            value = std::move(next);
            done  = true;
        }
        cv.notify_all();
    }

    int call_count()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return calls;
    }

    T get()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return value;
    }
};

template <typename T>
T drain_call(Dispatcher& dispatcher, OneShot<T>& sink)
{
    wait_for_dispatcher(dispatcher);
    REQUIRE(dispatcher.run_one());
    REQUIRE(sink.call_count() == 1);
    return sink.get();
}

Agent make_file_agent(const std::string& body)
{
    return make_agent("    def set_queue_on_main_fn(self, fn):\n        return 0\n" + body);
}

const std::string FILE_AGENT_BODY = R"PY(
    read_calls = 0
    list_calls = []
    thumb_calls = []

    class BadPathEntry(orca.printer_agent.PrinterFileEntry):
        @property
        def path(self):
            return "../escape"

    class BadPathTypeEntry(orca.printer_agent.PrinterFileEntry):
        @property
        def path(self):
            return b"bytes"

    class BadModifiedEntry(orca.printer_agent.PrinterFileEntry):
        @property
        def modified(self):
            return True

    class MutatingEntry(orca.printer_agent.PrinterFileEntry):
        entries = []

        @property
        def path(self):
            type(self).entries.clear()
            type(self).entries.append("not-an-entry")
            return "mutating/a.gcode"

    def supports_feature(self, dev_id, feature):
        if dev_id == "boom":
            raise RuntimeError("supports_feature boom")
        if feature == "printer_files" and dev_id == "dev-1":
            return True
        return False

    def files_list(self, dev_id, root, path, offset):
        type(self).list_calls.append((dev_id, root == orca.printer_agent.PrinterFileRoot.Timelapse, path, offset))
        E = orca.printer_agent.PrinterFileEntry
        if path == "empty":
            return (0, [], False)
        if path == "fail":
            return (-14, [], False)
        if path == "sub":
            if offset > 0:
                return (0, [], False)
            return (0, [E("sub/a.gcode", 12, 100), E("sub/dir", 0, 90, True)], True)
        if path == "offset":
            return (0, [E("offset/f.gcode", offset + 1, 10)], True)
        if path == "wrong_parent":
            return (0, [E("other/x.gcode", 1)], False)
        if path == "modified_overflow":
            return (0, [E("x.gcode", 1, 2 ** 31)], False)
        if path == "size_overflow":
            return (0, [E("x.gcode", 2 ** 63)], False)
        if path == "bad_path":
            return (0, [self.BadPathEntry("x.gcode", 1)], False)
        if path == "bad_path_type":
            return (0, [self.BadPathTypeEntry("x.gcode", 1)], False)
        if path == "bad_modified_type":
            return (0, [self.BadModifiedEntry("x.gcode", 1)], False)
        if path == "mutating":
            entries = [self.MutatingEntry("mutating/a.gcode", 1), E("mutating/b.gcode", 2)]
            self.MutatingEntry.entries = entries
            return (0, entries, False)
        if path == "bad_entries":
            return (0, "nope", False)
        if path == "bad_status":
            return (True, [], False)
        if path == "positive_status":
            return (1, [], False)
        if path == "bad_truncated":
            return (0, [], 1)
        if path == "short_tuple":
            return (0, [])
        if path == "coroutine":
            async def later():
                return (0, [], False)
            return later()
        if root == orca.printer_agent.PrinterFileRoot.Timelapse:
            return (0, [E("clip.mp4", 7, 50)], False)
        return (0, [E("root.gcode", 5, 10)], False)

    def files_thumbnail(self, dev_id, root, path):
        type(self).thumb_calls.append((dev_id, root == orca.printer_agent.PrinterFileRoot.Timelapse, path))
        if path == "pic.png":
            return (0, b"\x89PNG\r\n\x1a\n\x00\x01")
        if path == "pic.jpg":
            return (0, b"\xff\xd8\xff\xe0\x00\x10JFIF\x00")
        if path == "video.mp4":
            if root == orca.printer_agent.PrinterFileRoot.Timelapse:
                return (0, b"jpeg-data")
            return (0, b"")
        if path == "none":
            return (0, b"")
        if path == "missing":
            return (-14, b"")
        if path == "bad_str":
            return (0, "text")
        if path == "bad_bytearray":
            return (0, bytearray(b"x"))
        if path == "bad_status":
            return (True, b"")
        if path == "short_tuple":
            return (0,)
        return (0, b"")

    def files_metadata(self, dev_id, path):
        M = orca.printer_agent.PrinterFileMetadata
        if path == "cube.gcode":
            return (0, M(123, 456.5, 7.25, [1, 2]))
        if path == "none":
            return (0, None)
        if path == "error_none":
            return (-14, None)
        if path == "bad_object":
            return (0, object())
        if path == "negative_time":
            return (0, M(-1, 0.0, 0.0))
        if path == "negative_filament":
            return (0, M(0, -1.0, 0.0))
        if path == "nan_filament":
            return (0, M(0, float("nan"), 0.0))
        if path == "bad_plates":
            return (0, M(0, 0.0, 0.0, [2, 1]))
        if path == "zero_plate":
            return (0, M(0, 0.0, 0.0, [0, 1]))
        if path == "short_tuple":
            return (0,)
        return (0, M(0, 0.0, 0.0))

    def files_read(self, dev_id, root, path, offset, length):
        type(self).read_calls += 1
        if path == "short":
            if offset == 0:
                return (0, b"ab")
            if offset == 2:
                return (0, b"cde")
            return (0, b"")
        if path == "empty":
            if offset == 0 and length == 1:
                return (0, b"")
            return (0, b"x")
        if path == "eof":
            if offset == 0:
                return (0, b"ab")
            return (0, b"")
        if path == "big":
            return (0, b"abc")
        if path == "bin":
            if offset == 0:
                return (0, bytes([0, 255, 65]))
            return (0, b"")
        if path == "missing":
            raise FileNotFoundError("missing")
        if path == "timeout":
            raise TimeoutError("timeout")
        if path == "notimpl":
            raise NotImplementedError("notimpl")
        if path == "connection":
            raise ConnectionError("connection")
        if path == "other":
            raise RuntimeError("other")
        if path == "bad_status":
            return (True, b"")
        if path == "bad_payload":
            return (0, "text")
        if path == "bad_coroutine":
            async def later():
                return (0, b"")
            return later()
        if path == "short_tuple":
            return (0,)
        return (0, b"")

    def files_delete(self, dev_id, root, path):
        if path == "missing":
            raise FileNotFoundError("missing")
        if path == "timeout":
            raise TimeoutError("timeout")
        if path == "notimpl":
            raise NotImplementedError("notimpl")
        if path == "connection":
            raise ConnectionError("connection")
        if path == "other":
            raise RuntimeError("other")
        if path == "refuse":
            return -14
        if path == "bool":
            return True
        if path == "positive":
            return 1
        return 0

    def files_read_project(self, dev_id, rel_path):
        if rel_path == "Metadata/slice_info.config":
            return (0, bytes([0, 255, 65]))
        if rel_path == "missing":
            return (-14, b"")
        if rel_path == "bad":
            return (0, "text")
        if rel_path == "short_tuple":
            return (0,)
        return (0, b"")

    def files_move(self, dev_id, path, to):
        C = orca.printer_agent.PrinterFileChange
        if path == "refused":
            return C(True, -14, "no entry")
        if path == "unanswered":
            return C(False, -7010)
        if path == "bad":
            return "change"
        if path == "inconsistent":
            return C(False, 0)
        return C(True, 0)

    def files_mkdir(self, dev_id, path):
        C = orca.printer_agent.PrinterFileChange
        if path == "refused":
            return C(True, -19, "exists")
        if path == "bad":
            return object()
        return C(True, 0)

    def files_rmdir(self, dev_id, path):
        C = orca.printer_agent.PrinterFileChange
        if path == "refused":
            return C(False, -7010)
        if path == "bad":
            return object()
        return C(True, 0)
)PY";

struct ListResult
{
    int                           result = 0;
    std::vector<PrinterFileEntry> files;
    bool                          truncated = false;
};

ListResult call_list(IPrinterAgent& agent, Dispatcher& dispatcher, const std::string& path,
                     PrinterFileRoot root = PrinterFileRoot::GCodes, std::size_t offset = 0)
{
    auto sink = std::make_shared<OneShot<ListResult>>();
    const int sent = agent.list_printer_files("dev-1", root, path, offset,
                                              [sink](int result, std::vector<PrinterFileEntry> files, bool truncated) {
                                                  sink->set(ListResult{result, std::move(files), truncated});
                                              }).native_code;
    REQUIRE(sent == 0);
    return drain_call(dispatcher, *sink);
}

struct ImageResult
{
    int         result = 0;
    std::string image;
};

ImageResult call_thumbnail(IPrinterAgent& agent, Dispatcher& dispatcher, PrinterFileRoot root, const std::string& path)
{
    auto sink = std::make_shared<OneShot<ImageResult>>();
    const int sent = agent.get_printer_file_thumbnail("dev-1", root, path,
                                                      [sink](int result, std::string image) {
                                                          sink->set(ImageResult{result, std::move(image)});
                                                      }).native_code;
    REQUIRE(sent == 0);
    return drain_call(dispatcher, *sink);
}

struct MetadataResult
{
    int                  result = 0;
    PrinterFileMetadata  meta;
};

MetadataResult call_metadata(IPrinterAgent& agent, Dispatcher& dispatcher, const std::string& path)
{
    auto sink = std::make_shared<OneShot<MetadataResult>>();
    const int sent = agent.get_printer_file_metadata("dev-1", path,
                                                     [sink](int result, PrinterFileMetadata meta) {
                                                         sink->set(MetadataResult{result, std::move(meta)});
                                                     }).native_code;
    REQUIRE(sent == 0);
    return drain_call(dispatcher, *sink);
}

int call_delete(IPrinterAgent& agent, Dispatcher& dispatcher, const std::string& path,
                PrinterFileRoot root = PrinterFileRoot::GCodes)
{
    auto sink = std::make_shared<OneShot<int>>();
    const int sent = agent.delete_printer_file("dev-1", root, path, [sink](int result) { sink->set(result); }).native_code;
    REQUIRE(sent == 0);
    return drain_call(dispatcher, *sink);
}

struct ProjectResult
{
    int         result = 0;
    std::string bytes;
};

ProjectResult call_read_project(IPrinterAgent& agent, Dispatcher& dispatcher, const std::string& rel_path)
{
    auto sink = std::make_shared<OneShot<ProjectResult>>();
    const int sent = agent.read_project_file("dev-1", rel_path,
                                             [sink](int result, std::string bytes) {
                                                 sink->set(ProjectResult{result, std::move(bytes)});
                                             }).native_code;
    REQUIRE(sent == 0);
    return drain_call(dispatcher, *sink);
}

struct ReadState
{
    std::mutex                      mutex;
    std::condition_variable         cv;
    bool                            done = false;
    int                             result = 0;
    int                             done_calls = 0;
    int                             chunk_calls = 0;
    std::vector<std::uint64_t>      probe_offsets;
    std::vector<std::uint64_t>      chunk_offsets;
    std::string                     bytes;
    std::thread::id                 done_thread;
    std::thread::id                 chunk_thread;

    bool on_chunk(std::uint64_t offset, std::string data)
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++chunk_calls;
        if (data.empty()) {
            probe_offsets.push_back(offset);
        } else {
            chunk_offsets.push_back(offset);
            bytes += data;
            chunk_thread = std::this_thread::get_id();
        }
        return true;
    }

    void on_done(int value)
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++done_calls;
        if (!done) {
            done        = true;
            result      = value;
            done_thread = std::this_thread::get_id();
        }
        cv.notify_all();
    }

    bool wait(std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this] { return done; });
    }
};

void read_and_wait(IPrinterAgent& agent, const std::string& path, std::uint64_t size, ReadState& state)
{
    const int sent = agent.read_printer_file("dev-1", PrinterFileRoot::GCodes, path, size,
                                             [&state](std::uint64_t offset, std::string data) {
                                                 return state.on_chunk(offset, std::move(data));
                                             },
                                             [&state](int result) { state.on_done(result); }).native_code;
    REQUIRE(sent == 0);
    bool ready = false;
    {
        py::gil_scoped_release nogil;
        ready = state.wait();
    }
    REQUIRE(ready);
    REQUIRE(state.done_calls == 1);
}

class TestFileJob final : public PrinterAgentFileJob
{
public:
    using PrinterAgentFileJob::PrinterAgentFileJob;

    std::function<void()>    run_body;
    std::function<void(int)> cancel_body;

    void run() override
    {
        if (run_body)
            run_body();
    }

    void run_cancelled(int result) override
    {
        if (cancel_body)
            cancel_body(result);
    }
};

struct CounterSignal
{
    std::mutex              mutex;
    std::condition_variable cv;
    int                     count = 0;

    void increment()
    {
        std::lock_guard<std::mutex> lock(mutex);
        ++count;
        cv.notify_all();
    }

    bool wait_at_least(int wanted, std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this, wanted] { return count >= wanted; });
    }

    int get()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return count;
    }
};

struct BlockingJobState
{
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    started  = false;
    bool                    released = false;
    std::thread::id         worker_thread;

    void mark_started()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            worker_thread = std::this_thread::get_id();
            started       = true;
        }
        cv.notify_all();
    }

    bool wait_started(std::chrono::milliseconds timeout = std::chrono::seconds(5))
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this] { return started; });
    }

    void wait_for_release()
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this] { return released; });
    }

    void release()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        cv.notify_all();
    }

    std::thread::id worker()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return worker_thread;
    }
};

struct ReleaseBlockingJob
{
    std::shared_ptr<BlockingJobState> state;

    ~ReleaseBlockingJob()
    {
        if (state)
            state->release();
    }
};

} // namespace

TEST_CASE("A Python agent receives a print job in the documented fields", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil; // released before plugin_system's destructor shuts Python down

    const Agent agent = make_agent(
        "    def start_print(self, params, update_fn, cancel_fn, wait_fn):\n"
        "        self.job = {name: getattr(params, name) for name in dir(params) if not name.startswith('_')}\n"
        "        return 0\n");

    PrintRequest request;
    request.dev_id        = "dev";
    request.dev_name      = "Printer";
    request.connection    = PrinterConnection::Cloud;
    request.path          = JobPath::Cloud;
    request.local_file    = "/tmp/job.3mf";
    request.config_file   = "/tmp/config.3mf";
    request.job_name      = "Cube";
    request.target_folder = "jobs";
    request.plate         = 3;
    request.access        = {"10.0.0.2", "bblp", "secret", true, false};
    request.options.emplace();
    request.options->timelapse                 = true;
    request.options->external_change_assist    = true;
    request.options->bed_leveling              = 2;
    request.options->flow_calibration          = 1;
    request.options->nozzle_offset_calibration = 2;
    request.bambu.preset_name       = "0.20mm";
    request.bambu.comments          = "no_ip";
    request.bambu.bed_type          = "hot_plate";
    request.bambu.nozzle_mapping    = "{}";
    request.bambu.nozzles_info      = "[]";
    request.bambu.origin_profile_id = 11;
    request.bambu.stl_design_id     = 12;
    request.bambu.origin_model_id   = "model";
    request.bambu.bed_leveling      = true;
    request.bambu.flow_cali         = true;
    request.bambu.layer_inspect     = true;
    request.bambu.use_ams           = true;
    request.bambu.try_emmc          = true;
    for (const auto& slot : {std::pair{0, 2}, std::pair{1, 3}, std::pair{128, 0}, std::pair{255, 0}, std::pair{-1, -1}}) {
        FilamentAssignment filament;
        if (slot.first >= 0)
            filament.slot = FilamentSlot{slot.first, slot.second, std::nullopt};
        filament.type = "PLA";
        request.filaments.push_back(filament);
    }
    request.filaments[0].filament_id  = "GFL99";
    request.filaments[0].target_color = "FF0000FF";
    request.filaments[0].source_color = "FF0000";
    request.filaments[0].nozzle_id    = 1;

    REQUIRE(agent->print(request, nullptr, nullptr, nullptr).native_code == 0);
    const py::dict job  = agent.instance.attr("job");
    const auto     text = [&job](const char* name) { return job[name].cast<std::string>(); };
    const auto     flag = [&job](const char* name) { return job[name].cast<bool>(); };
    const auto     number = [&job](const char* name) { return job[name].cast<int>(); };

    CHECK(job.size() == 41);
    CHECK(text("dev_id") == "dev");
    CHECK(text("dev_name") == "Printer");
    CHECK(text("connection_type") == "cloud");
    CHECK(text("filename") == "/tmp/job.3mf");
    CHECK(text("config_filename") == "/tmp/config.3mf");
    CHECK(text("project_name") == "Cube");
    CHECK(text("ftp_folder") == "jobs");
    CHECK(text("dst_file").empty());
    CHECK(text("task_name").empty());
    CHECK(text("ftp_file").empty());
    CHECK(text("ftp_file_md5").empty());
    CHECK(text("extra_options").empty());
    CHECK(number("plate_index") == 3);
    CHECK(text("dev_ip") == "10.0.0.2");
    CHECK(text("username") == "bblp");
    CHECK(text("password") == "secret");
    CHECK(flag("use_ssl_for_ftp"));
    CHECK_FALSE(flag("use_ssl_for_mqtt"));
    CHECK(text("print_type") == "from_normal");
    CHECK(flag("task_record_timelapse"));
    CHECK(flag("task_ext_change_assist"));
    CHECK(number("auto_bed_leveling") == 2);
    CHECK(number("auto_flow_cali") == 1);
    CHECK(number("auto_offset_cali") == 2);
    CHECK(text("preset_name") == "0.20mm");
    CHECK(text("comments") == "no_ip");
    CHECK(text("task_bed_type") == "hot_plate");
    CHECK(text("nozzle_mapping") == "{}");
    CHECK(text("nozzles_info") == "[]");
    CHECK(number("origin_profile_id") == 11);
    CHECK(number("stl_design_id") == 12);
    CHECK(text("origin_model_id") == "model");
    CHECK(flag("task_bed_leveling"));
    CHECK(flag("task_flow_cali"));
    CHECK_FALSE(flag("task_vibration_cali"));
    CHECK(flag("task_layer_inspect"));
    CHECK(flag("task_use_ams"));
    CHECK(flag("try_emmc_print"));

    // The tray index counts through the four-lane units; an AMS HT and an external spool have their own.
    CHECK(json::parse(text("ams_mapping")) == json::array({2, 7, 128, -1, -1}));
    const json slots = json::parse(text("ams_mapping2"));
    CHECK(slots.at(1) == json({{"ams_id", 1}, {"slot_id", 3}}));
    CHECK(slots.at(3) == json({{"ams_id", 255}, {"slot_id", 0}}));
    CHECK(slots.at(4) == json({{"ams_id", 255}, {"slot_id", 255}}));
    const json info = json::parse(text("ams_mapping_info"));
    CHECK(info.at(0) == json({{"ams", 2}, {"sourceColor", "FF0000"}, {"targetColor", "FF0000FF"}, {"filamentId", "GFL99"},
                              {"filamentType", "PLA"}, {"nozzleId", 1}}));
    CHECK(info.at(1).at("ams") == 7);
    CHECK(info.at(3).at("ams") == 255);
    CHECK(info.at(4).at("ams") == -1);
    CHECK_FALSE(info.at(4).contains("sourceColor"));
}

TEST_CASE("A Python agent that calls the base print method gets the failure value", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil; // released before plugin_system's destructor shuts Python down

    PrintRequest request;
    request.path      = JobPath::Cloud;
    const Agent agent = make_agent("    def start_print(self, params, update_fn, cancel_fn, wait_fn):\n"
                                   "        return super().start_print(params, update_fn, cancel_fn, wait_fn)\n");
    CHECK(agent->print(request, nullptr, nullptr, nullptr).native_code == -1);
}

TEST_CASE("Each path of a job reaches its own method of a Python agent", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil; // released before plugin_system's destructor shuts Python down

    const Agent agent = make_agent("    calls = []\n"
                                   "    def start_local_print(self, params, update_fn, cancel_fn): return self.called('lan', params)\n"
                                   "    def start_print(self, params, update_fn, cancel_fn, wait_fn): return self.called('cloud', params)\n"
                                   "    def start_send_gcode_to_sdcard(self, params, update_fn, cancel_fn, wait_fn): return self.called('send', params)\n"
                                   "    def start_sdcard_print(self, params, update_fn, cancel_fn): return self.called('stored', params)\n"
                                   "    def start_local_print_with_record(self, params, update_fn, cancel_fn, wait_fn):\n"
                                   "        self.called('record', params)\n"
                                   "        return -2030\n"
                                   "    def called(self, name, params):\n"
                                   "        self.calls.append((name + ' ' + params.comments).strip())\n"
                                   "        return 0\n");
    const auto calls = [&agent] {
        const auto made = agent.instance.attr("calls").cast<std::vector<std::string>>();
        agent.instance.attr("calls").attr("clear")();
        return made;
    };
    PrintRequest request;
    CHECK(agent->send(request, nullptr, nullptr).ok());
    CHECK(agent->print_stored(request, nullptr, nullptr).ok());
    CHECK(agent->print(request, nullptr, nullptr, nullptr).ok());
    CHECK(calls() == std::vector<std::string>{"send", "stored", "lan"});
    request.path = JobPath::Cloud;
    CHECK(agent->print(request, nullptr, nullptr, nullptr).ok());
    CHECK(calls() == std::vector<std::string>{"cloud"});
    request.path = JobPath::LanWithRecord;
    CHECK(agent->print(request, nullptr, nullptr, nullptr).native_code == -2030);
    CHECK(calls() == std::vector<std::string>{"record"});
    request.path = JobPath::LanThenCloud;
    CHECK(agent->print(request, nullptr, nullptr, nullptr).ok());
    CHECK(calls() == std::vector<std::string>{"record", "cloud failed(-2030)"});
}

TEST_CASE("An error a Python agent reports keeps its own code and words", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil; // released before plugin_system's destructor shuts Python down

    const Agent agent = make_agent("    def start_local_print(self, params, update_fn, cancel_fn):\n"
                                   "        update_fn(1, 50, 'half')\n"
                                   "        update_fn(7, -7033, 'worker error')\n"
                                   "        return -7033\n");
    int               percent = 0;
    const AgentResult result  = agent->print(PrintRequest{}, [&percent](const JobProgress& progress) { percent = progress.percent; }, nullptr, nullptr);
    CHECK(percent == 50);
    CHECK(result.error == AgentError::Unknown);
    CHECK(result.native_code == -7033);
    REQUIRE(result.reported.has_value());
    CHECK(result.reported->code == -7033);
    CHECK(result.reported->message == "worker error");
}

TEST_CASE("A printer agent operation that raises answers like a missing agent", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil; // released before plugin_system's destructor shuts Python down

    auto agent = make_agent(define_all(", *args", "raise RuntimeError('boom')"));
    REQUIRE(agent.agent);

    check_answers_like_no_agent(*agent);

    // The interpreter stays usable.
    CHECK(py::eval("1 + 1").cast<int>() == 2);
}

TEST_CASE("A printer agent that omits its operations answers like a missing agent", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("");
    REQUIRE(agent.agent);

    check_answers_like_no_agent(*agent);
}

TEST_CASE("A printer agent uses IPrinterAgent defaults for omitted commands", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    def send_message(self, dev_id, json_str, qos, flag): return 7\n"
                            "    def send_message_to_printer(self, dev_id, json_str, qos, flag): return 8\n");
    REQUIRE(agent.agent);

    CHECK_FALSE(agent->supports_upload_directories());
    CHECK(agent->command_xyz_abs("dev", 1, false).native_code == 7);
    CHECK(agent->command_set_nozzle("dev", 200, 2, true).native_code == 8);
    CHECK(agent->command_ams_refresh_rfid("dev", -1, 0, 3, false).native_code == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
}

TEST_CASE("Python sees the result of a printer command as a number", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    def send_message(self, dev_id, json_str, qos, flag): return -7033\n"
                            "    def command_go_home(self, *args):\n"
                            "        self.base = super().command_go_home(*args)\n"
                            "        return self.base\n"
                            "    def command_start_camera(self, dev_id): return super().command_start_camera(dev_id)\n"
                            "    def command_auto_leveling(self, *args): return None\n");
    REQUIRE(agent.agent);

    const AgentResult home = agent->command_go_home("dev", false, false, 1, false);
    CHECK(home.error == AgentError::Unknown);
    CHECK(home.native_code == -7033);
    CHECK(py::isinstance<py::int_>(agent.instance.attr("base")));
    CHECK(agent.instance.attr("base").cast<int>() == -7033);
    CHECK(agent->command_start_camera("dev").error == AgentError::NotSupported);
    // An override that forgets to return a value failed.
    CHECK_FALSE(agent->command_auto_leveling("dev", 2, false).ok());
}

TEST_CASE("A printer agent operation returning the wrong type answers like a missing agent", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent(define_all(", *args", "return object()"));
    REQUIRE(agent.agent);

    check_answers_like_no_agent(*agent);
}

TEST_CASE("A working printer agent's answers reach the host unchanged", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    def get_agent_info(self): return orca.printer_agent.AgentInfo('id', 'name', '1', 'description')\n"
                            "    def lookup_error(self, query):\n"
                            "        info = orca.printer_agent.PrinterErrorInfo()\n"
                            "        info.message = 'agent message'\n"
                            "        info.image = '/tmp/agent.png'\n"
                            "        info.buttons = [5, 11]\n"
                            "        return info\n"
                            "    def disconnect_printer(self): return 7\n"
                            "    def start_discovery(self, start, sending): return start and not sending\n"
                            "    def get_user_selected_machine(self): return 'machine'\n"
                            "    def get_filament_sync_mode(self): return orca.printer_agent.FilamentSyncMode.Pull\n"
                            "    def supports_upload_directories(self): return True\n"
                            "    def get_printer_web_url(self, dev_id): return 'http://' + dev_id\n"
                            "    def get_printer_admin_url(self, dev_id): return 'http://' + dev_id + '/admin'\n"
                            "    def request_bind_ticket(self): return (3, 'ticket')\n"
                            "    def bind_detect(self, dev_ip, sec_link, detect):\n"
                            "        detect.dev_id = dev_ip\n"
                            "        return 0\n");
    REQUIRE(agent.agent);

    std::string  ticket;
    detectResult detect;

    CHECK(agent->get_agent_info().id == "id");
    PrinterErrorQuery query;
    query.kind = PrinterErrorKind::hms;
    const auto error_info = agent->lookup_error(query);
    REQUIRE(error_info.has_value());
    REQUIRE(error_info->message.has_value());
    CHECK(*error_info->message == "agent message");
    REQUIRE(error_info->image.has_value());
    CHECK(*error_info->image == "/tmp/agent.png");
    REQUIRE(error_info->buttons.has_value());
    REQUIRE(error_info->buttons->size() == 2);
    CHECK((*error_info->buttons)[0] == 5);
    CHECK((*error_info->buttons)[1] == 11);
    CHECK(agent->disconnect_printer().native_code == 7);
    CHECK(agent->start_discovery(true, false));
    CHECK(agent->get_user_selected_machine() == "machine");
    CHECK(agent->get_filament_sync_mode() == FilamentSyncMode::pull);
    CHECK(agent->supports_upload_directories());
    CHECK(agent->get_printer_web_url("printer") == "http://printer");
    CHECK(agent->get_printer_admin_url("printer") == "http://printer/admin");
    CHECK(agent->request_bind_ticket(&ticket) == 3);
    CHECK(ticket == "ticket");
    CHECK(agent->bind_detect("192.168.0.2", "secure", detect).native_code == 0);
    CHECK(detect.dev_id == "192.168.0.2");
}

TEST_CASE("A printer agent's disconnect_printer is not waited for past its deadline while the app closes", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    release = __import__('threading').Event()\n"
                            "    calls = 0\n"
                            "    def disconnect_printer(self):\n"
                            "        type(self).calls += 1\n"
                            "        type(self).release.wait()\n"
                            "        return 0\n");
    REQUIRE(agent.agent);
    const auto capability = std::dynamic_pointer_cast<PluginCapabilityInterface>(agent.agent);
    REQUIRE(capability);

    PluginManager::instance().set_shutting_down();
    int                                 first = 0;
    int                                 second = 0;
    std::chrono::steady_clock::duration waited{};
    {
        // As at app exit: the closing UI thread does not hold the GIL. It disconnects the agent twice,
        // once as the live agent and once from the agent cache.
        py::gil_scoped_release nogil;
        const auto start = std::chrono::steady_clock::now();
        first            = agent->disconnect_printer().native_code;
        second           = agent->disconnect_printer().native_code;
        waited           = std::chrono::steady_clock::now() - start;
    }
    CHECK(first == -1);
    CHECK(second == -1);
    CHECK(waited < std::chrono::seconds(5)); // one 3 s deadline, not two
    // At most once: on a slow machine the call can be abandoned before its thread reaches Python.
    CHECK(agent.instance.attr("calls").cast<int>() <= 1);

    // Let the abandoned call finish before the agent is destroyed.
    agent.instance.attr("release").attr("set")();
    {
        py::gil_scoped_release nogil;
        for (int i = 0; i < 500 && capability->ref_count() > 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(capability->ref_count() == 0);
}

TEST_CASE("A printer agent's disconnect_printer still answers while the app closes", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    def disconnect_printer(self): return 5\n");
    REQUIRE(agent.agent);

    PluginManager::instance().set_shutting_down();
    int result = 0;
    {
        py::gil_scoped_release nogil;
        result = agent->disconnect_printer().native_code;
    }
    CHECK(result == 5);
}

TEST_CASE("A printer agent without file hooks keeps the default unsupported file contract", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("");
    REQUIRE(agent.agent);

    CHECK_FALSE(agent->supports_feature("dev-1", "printer_files"));
    CHECK_FALSE(agent->supports_feature("dev-1", "unknown"));

    int list_result = 0;
    int list_calls  = 0;
    const int list_sent = agent->list_printer_files(
        "dev-1", PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<PrinterFileEntry>, bool) {
            list_result = result;
            ++list_calls;
        }).native_code;
    CHECK(list_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(list_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(list_calls == 1);

    int thumbnail_result = 0;
    int thumbnail_calls  = 0;
    const int thumbnail_sent = agent->get_printer_file_thumbnail(
        "dev-1", PrinterFileRoot::GCodes, "cube.gcode", [&](int result, std::string) {
            thumbnail_result = result;
            ++thumbnail_calls;
        }).native_code;
    CHECK(thumbnail_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(thumbnail_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(thumbnail_calls == 1);

    int chunk_calls = 0;
    int done_calls  = 0;
    const int read_sent = agent->read_printer_file(
        "dev-1", PrinterFileRoot::GCodes, "cube.gcode", 1,
        [&](std::uint64_t, std::string) {
            ++chunk_calls;
            return true;
        },
        [&](int) { ++done_calls; }).native_code;
    CHECK(read_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(chunk_calls == 0);
    CHECK(done_calls == 0);

    int delete_result = 0;
    int delete_calls  = 0;
    const int delete_sent = agent->delete_printer_file(
        "dev-1", PrinterFileRoot::GCodes, "cube.gcode", [&](int result) {
            delete_result = result;
            ++delete_calls;
        }).native_code;
    CHECK(delete_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(delete_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(delete_calls == 1);

    int metadata_result = 0;
    int metadata_calls  = 0;
    const int metadata_sent = agent->get_printer_file_metadata(
        "dev-1", "cube.gcode", [&](int result, PrinterFileMetadata) {
            metadata_result = result;
            ++metadata_calls;
        }).native_code;
    CHECK(metadata_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(metadata_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(metadata_calls == 1);

    int project_result = 0;
    int project_calls  = 0;
    const int project_sent = agent->read_project_file(
        "dev-1", "Metadata/slice_info.config", [&](int result, std::string) {
            project_result = result;
            ++project_calls;
        }).native_code;
    CHECK(project_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(project_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(project_calls == 1);

    auto check_unsupported_change = [&](const char* name, const std::function<int(PrinterFileChangeFn)>& send) {
        CAPTURE(name);
        PrinterFileChange change;
        int               calls = 0;
        const int         sent  = send([&](PrinterFileChange value) {
            change = std::move(value);
            ++calls;
        });
        CHECK(sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        CHECK(calls == 1);
        CHECK_FALSE(change.answered);
        CHECK(change.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        CHECK(change.reason.empty());
        CHECK(change.err_code == 0u);
    };
    check_unsupported_change("move", [&](PrinterFileChangeFn callback) {
        return agent->move_printer_file("dev-1", "a.gcode", "b.gcode", std::move(callback)).native_code;
    });
    check_unsupported_change("mkdir", [&](PrinterFileChangeFn callback) {
        return agent->make_printer_directory("dev-1", "folder", std::move(callback)).native_code;
    });
    check_unsupported_change("rmdir", [&](PrinterFileChangeFn callback) {
        return agent->remove_printer_directory("dev-1", "folder", std::move(callback)).native_code;
    });

    CHECK_FALSE(agent->supports_files_batch("dev-1"));
    int batch_calls = 0;
    const int batch_sent = agent->delete_printer_files(
        "dev-1", PrinterFileRoot::GCodes, {"a.gcode"}, [&](const PrinterFileDeleteOutcome&) { ++batch_calls; }).native_code;
    CHECK(batch_sent == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(batch_calls == 0);
}

TEST_CASE("A printer agent reports supports_feature per device and contains hook failures", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_agent("    def supports_feature(self, dev_id, feature):\n"
                            "        if dev_id == 'boom':\n"
                            "            raise RuntimeError('boom')\n"
                            "        return feature == 'printer_files' and dev_id == 'dev-1'\n");
    REQUIRE(agent.agent);

    CHECK(agent->supports_feature("dev-1", "printer_files"));
    CHECK_FALSE(agent->supports_feature("dev-2", "printer_files"));
    CHECK_FALSE(agent->supports_feature("dev-1", "unknown"));
    bool boom_result = true;
    CHECK_NOTHROW(boom_result = agent->supports_feature("boom", "printer_files"));
    CHECK_FALSE(boom_result);
}

TEST_CASE("Printer file DTOs reject bool-as-int, bytes paths, and inconsistent changes", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    (void) PythonPluginBridge::instance();
    py::object pa = py::module_::import("orca").attr("printer_agent");

    py::object entry_cls = pa.attr("PrinterFileEntry");
    CHECK_THROWS_AS(entry_cls(py::str("a.gcode"), py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(entry_cls(py::str("a.gcode"), py::int_(1), py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(entry_cls(py::str("a.gcode"), py::int_(1), py::int_(0), py::int_(1)), py::error_already_set);
    CHECK_THROWS_AS(entry_cls(py::bytes("a.gcode"), py::int_(1)), py::error_already_set);
    CHECK_THROWS_AS(entry_cls(py::str("../escape"), py::int_(1)), py::error_already_set);
    CHECK_THROWS_AS(entry_cls(py::str("/absolute"), py::int_(1)), py::error_already_set);

    py::object entry = entry_cls(py::str("a.gcode"), py::int_(3));
    CHECK(entry.attr("name").cast<std::string>() == "a.gcode");
    py::setattr(entry, "path", py::str("sub/b.gcode"));
    CHECK(entry.attr("name").cast<std::string>() == "b.gcode");
    CHECK_THROWS_AS(py::setattr(entry, "path", py::str("../bad")), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(entry, "path", py::bytes("b.gcode")), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(entry, "size", py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(entry, "modified", py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(entry, "is_dir", py::int_(1)), py::error_already_set);

    py::object meta_cls = pa.attr("PrinterFileMetadata");
    CHECK_THROWS_AS(meta_cls(py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(meta_cls(py::int_(0), py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(meta_cls(py::int_(0), py::float_(1.0), py::str("x")), py::error_already_set);
    py::list bad_plates;
    bad_plates.append(py::bool_(true));
    CHECK_THROWS_AS(meta_cls(py::int_(0), py::float_(0.0), py::float_(0.0), bad_plates), py::error_already_set);

    py::object meta = meta_cls();
    py::setattr(meta, "estimated_time", py::int_(42));
    CHECK(meta.attr("estimated_time").cast<int>() == 42);
    CHECK_THROWS_AS(py::setattr(meta, "estimated_time", py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(meta, "filament_total", py::str("1")), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(meta, "filament_weight", py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(meta, "plates", bad_plates), py::error_already_set);

    py::object change_cls = pa.attr("PrinterFileChange");
    CHECK_THROWS_AS(change_cls(py::bool_(false), py::int_(0)), py::error_already_set);
    CHECK_THROWS_AS(change_cls(py::int_(1), py::int_(0)), py::error_already_set);
    CHECK_THROWS_AS(change_cls(py::bool_(true), py::bool_(false)), py::error_already_set);
    CHECK_THROWS_AS(change_cls(py::bool_(true), py::int_(0), py::bytes("x")), py::error_already_set);

    py::object change = change_cls(py::bool_(false), py::int_(-7010));
    CHECK_FALSE(change.attr("answered").cast<bool>());
    CHECK(change.attr("result").cast<int>() == -7010);
    CHECK(change.attr("err_code").cast<std::uint32_t>() == 0u);
    CHECK_THROWS_AS(py::setattr(change, "result", py::int_(0)), py::error_already_set);
    py::setattr(change, "result", py::int_(-14));
    py::setattr(change, "answered", py::bool_(true));
    CHECK(change.attr("answered").cast<bool>());
    CHECK_THROWS_AS(py::setattr(change, "result", py::bool_(true)), py::error_already_set);
    CHECK_THROWS_AS(py::setattr(change, "reason", py::bytes("x")), py::error_already_set);
}

TEST_CASE("A printer agent file listing validates roots, directories, offsets, and malformed entries", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    const ListResult root = call_list(*agent.agent, dispatcher, "");
    CHECK(root.result == 0);
    REQUIRE(root.files.size() == 1);
    CHECK(root.files[0].path == "root.gcode");
    CHECK(root.files[0].name == "root.gcode");
    CHECK(root.files[0].size == 5u);
    CHECK(root.files[0].modified == 10);
    CHECK_FALSE(root.files[0].is_dir);
    CHECK_FALSE(root.truncated);

    const ListResult timelapse = call_list(*agent.agent, dispatcher, "", PrinterFileRoot::Timelapse);
    CHECK(timelapse.result == 0);
    REQUIRE(timelapse.files.size() == 1);
    CHECK(timelapse.files[0].path == "clip.mp4");
    CHECK(timelapse.files[0].size == 7u);
    CHECK_FALSE(timelapse.truncated);

    const ListResult sub = call_list(*agent.agent, dispatcher, "sub");
    CHECK(sub.result == 0);
    REQUIRE(sub.files.size() == 2);
    CHECK(sub.files[0].path == "sub/a.gcode");
    CHECK(sub.files[0].name == "a.gcode");
    CHECK(sub.files[0].size == 12u);
    CHECK(sub.files[0].modified == 100);
    CHECK_FALSE(sub.files[0].is_dir);
    CHECK(sub.files[1].path == "sub/dir");
    CHECK(sub.files[1].name == "dir");
    CHECK(sub.files[1].is_dir);
    CHECK(sub.truncated);

    const ListResult offset = call_list(*agent.agent, dispatcher, "offset", PrinterFileRoot::GCodes, 3);
    CHECK(offset.result == 0);
    REQUIRE(offset.files.size() == 1);
    CHECK(offset.files[0].path == "offset/f.gcode");
    CHECK(offset.files[0].size == 4u);
    CHECK(offset.truncated);

    const ListResult empty = call_list(*agent.agent, dispatcher, "empty");
    CHECK(empty.result == 0);
    CHECK(empty.files.empty());
    CHECK_FALSE(empty.truncated);

    const ListResult failure = call_list(*agent.agent, dispatcher, "fail");
    CHECK(failure.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(failure.files.empty());
    CHECK_FALSE(failure.truncated);

    // The entry's path getter mutates the original list; parsing walks the owned snapshot, so the
    // originally listed entries survive the getter.
    const ListResult mutating = call_list(*agent.agent, dispatcher, "mutating");
    CHECK(mutating.result == 0);
    REQUIRE(mutating.files.size() == 2);
    CHECK(mutating.files[0].path == "mutating/a.gcode");
    CHECK(mutating.files[0].size == 1u);
    CHECK(mutating.files[1].path == "mutating/b.gcode");
    CHECK(mutating.files[1].size == 2u);
    CHECK_FALSE(mutating.truncated);

    const char* const invalid_paths[] = {"wrong_parent", "modified_overflow", "size_overflow", "bad_path",
                                         "bad_path_type", "bad_modified_type", "bad_entries", "bad_status",
                                         "positive_status", "bad_truncated", "short_tuple", "coroutine"};
    for (const char* path : invalid_paths) {
        CAPTURE(path);
        const ListResult invalid = call_list(*agent.agent, dispatcher, path);
        CHECK(invalid.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(invalid.files.empty());
        CHECK_FALSE(invalid.truncated);
    }
}

TEST_CASE("A printer agent thumbnail hook preserves binary bytes and rejects malformed results", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    const std::string png("\x89PNG\r\n\x1a\n\x00\x01", 10);
    const std::string jpg("\xff\xd8\xff\xe0\x00\x10JFIF\x00", 11);

    const ImageResult png_result = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::GCodes, "pic.png");
    CHECK(png_result.result == 0);
    CHECK(png_result.image == png);

    const ImageResult jpg_result = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::GCodes, "pic.jpg");
    CHECK(jpg_result.result == 0);
    CHECK(jpg_result.image == jpg);

    const ImageResult none_result = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::GCodes, "none");
    CHECK(none_result.result == 0);
    CHECK(none_result.image.empty());

    const ImageResult missing = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::GCodes, "missing");
    CHECK(missing.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(missing.image.empty());

    const ImageResult video = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::Timelapse, "video.mp4");
    CHECK(video.result == 0);
    CHECK(video.image == "jpeg-data");

    for (const char* path : {"bad_str", "bad_bytearray", "bad_status", "short_tuple"}) {
        CAPTURE(path);
        const ImageResult invalid = call_thumbnail(*agent.agent, dispatcher, PrinterFileRoot::GCodes, path);
        CHECK(invalid.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(invalid.image.empty());
    }
}

TEST_CASE("A printer agent metadata hook returns fields and rejects invalid metadata", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    const MetadataResult cube = call_metadata(*agent.agent, dispatcher, "cube.gcode");
    CHECK(cube.result == 0);
    CHECK(cube.meta.estimated_time == 123);
    CHECK_THAT(cube.meta.filament_total, Catch::Matchers::WithinAbs(456.5, 1e-9));
    CHECK_THAT(cube.meta.filament_weight, Catch::Matchers::WithinAbs(7.25, 1e-9));
    CHECK(cube.meta.plates == std::vector<int>{1, 2});

    const MetadataResult none = call_metadata(*agent.agent, dispatcher, "none");
    CHECK(none.result == BAMBU_NETWORK_ERR_INVALID_RESULT);

    const MetadataResult error_none = call_metadata(*agent.agent, dispatcher, "error_none");
    CHECK(error_none.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(error_none.meta.estimated_time == 0);

    for (const char* path : {"bad_object", "negative_time", "negative_filament", "nan_filament", "bad_plates",
                             "zero_plate", "short_tuple"}) {
        CAPTURE(path);
        const MetadataResult invalid = call_metadata(*agent.agent, dispatcher, path);
        CHECK(invalid.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    }
}

TEST_CASE("A printer agent read ranges deliver chunks and errors on the worker thread", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    const std::thread::id submitting_thread = std::this_thread::get_id();

    ReadState short_read;
    read_and_wait(*agent.agent, "short", 5, short_read);
    CHECK(short_read.result == 0);
    CHECK(short_read.bytes == "abcde");
    CHECK(short_read.probe_offsets == std::vector<std::uint64_t>{0, 2});
    CHECK(short_read.chunk_offsets == std::vector<std::uint64_t>{0, 2});
    CHECK(short_read.chunk_calls == 4);
    CHECK(short_read.done_calls == 1);
    CHECK(short_read.done_thread != submitting_thread);
    CHECK(short_read.chunk_thread == short_read.done_thread);

    ReadState empty;
    read_and_wait(*agent.agent, "empty", 0, empty);
    CHECK(empty.result == 0);
    CHECK(empty.bytes.empty());
    CHECK(empty.probe_offsets == std::vector<std::uint64_t>{0});
    CHECK(empty.chunk_offsets.empty());
    CHECK(empty.chunk_calls == 1);
    CHECK(empty.done_calls == 1);
    CHECK(empty.done_thread != submitting_thread);

    ReadState eof;
    read_and_wait(*agent.agent, "eof", 5, eof);
    CHECK(eof.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(eof.bytes == "ab");
    CHECK(eof.probe_offsets == std::vector<std::uint64_t>{0, 2});
    CHECK(eof.chunk_offsets == std::vector<std::uint64_t>{0});
    CHECK(eof.done_calls == 1);
    CHECK(eof.done_thread != submitting_thread);

    ReadState oversized;
    read_and_wait(*agent.agent, "big", 2, oversized);
    CHECK(oversized.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(oversized.bytes.empty());
    CHECK(oversized.done_calls == 1);
    CHECK(oversized.done_thread != submitting_thread);

    ReadState binary;
    read_and_wait(*agent.agent, "bin", 3, binary);
    std::string expected_binary;
    expected_binary.push_back('\0');
    expected_binary.push_back(static_cast<char>(0xff));
    expected_binary.push_back('A');
    CHECK(binary.result == 0);
    CHECK(binary.bytes == expected_binary);
    CHECK(binary.chunk_offsets == std::vector<std::uint64_t>{0});
    CHECK(binary.done_thread != submitting_thread);
    CHECK(binary.chunk_thread == binary.done_thread);

    const std::pair<const char*, int> failing[] = {
        {"missing", BAMBU_NETWORK_ERR_FILE_NOT_EXIST},
        {"timeout", BAMBU_NETWORK_ERR_TIMEOUT},
        {"notimpl", ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED},
        {"connection", BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED},
        {"other", BAMBU_NETWORK_ERR_INVALID_HANDLE},
        {"bad_status", BAMBU_NETWORK_ERR_INVALID_RESULT},
        {"bad_payload", BAMBU_NETWORK_ERR_INVALID_RESULT},
        {"bad_coroutine", BAMBU_NETWORK_ERR_INVALID_RESULT},
        {"short_tuple", BAMBU_NETWORK_ERR_INVALID_RESULT},
    };
    for (const auto& [path, expected] : failing) {
        CAPTURE(path);
        ReadState state;
        read_and_wait(*agent.agent, path, 1, state);
        CHECK(state.result == expected);
        CHECK(state.bytes.empty());
        CHECK(state.done_calls == 1);
        CHECK(state.done_thread != submitting_thread);
    }
}

TEST_CASE("A printer agent deletes files, reads project files, and maps Python exceptions", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    CHECK(call_delete(*agent.agent, dispatcher, "ok.gcode") == 0);
    CHECK(call_delete(*agent.agent, dispatcher, "refuse") == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(call_delete(*agent.agent, dispatcher, "bool") == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(call_delete(*agent.agent, dispatcher, "positive") == BAMBU_NETWORK_ERR_INVALID_RESULT);

    const std::pair<const char*, int> exceptions[] = {
        {"missing", BAMBU_NETWORK_ERR_FILE_NOT_EXIST},
        {"timeout", BAMBU_NETWORK_ERR_TIMEOUT},
        {"notimpl", ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED},
        {"connection", BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED},
        {"other", BAMBU_NETWORK_ERR_INVALID_HANDLE},
    };
    for (const auto& [path, expected] : exceptions) {
        CAPTURE(path);
        CHECK(call_delete(*agent.agent, dispatcher, path) == expected);
    }

    std::string expected_binary;
    expected_binary.push_back('\0');
    expected_binary.push_back(static_cast<char>(0xff));
    expected_binary.push_back('A');
    const ProjectResult project = call_read_project(*agent.agent, dispatcher, "Metadata/slice_info.config");
    CHECK(project.result == 0);
    CHECK(project.bytes == expected_binary);

    const ProjectResult missing = call_read_project(*agent.agent, dispatcher, "missing");
    CHECK(missing.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(missing.bytes.empty());

    for (const char* path : {"bad", "short_tuple"}) {
        CAPTURE(path);
        const ProjectResult invalid = call_read_project(*agent.agent, dispatcher, path);
        CHECK(invalid.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(invalid.bytes.empty());
    }
}

TEST_CASE("A printer agent validates storage change objects and refusals", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    auto move = [&](const std::string& path) {
        auto sink = std::make_shared<OneShot<PrinterFileChange>>();
        const int sent = agent->move_printer_file("dev-1", path, "to.gcode", [sink](PrinterFileChange change) {
            sink->set(std::move(change));
        }).native_code;
        REQUIRE(sent == 0);
        return drain_call(dispatcher, *sink);
    };
    auto mkdir = [&](const std::string& path) {
        auto sink = std::make_shared<OneShot<PrinterFileChange>>();
        const int sent = agent->make_printer_directory("dev-1", path, [sink](PrinterFileChange change) {
            sink->set(std::move(change));
        }).native_code;
        REQUIRE(sent == 0);
        return drain_call(dispatcher, *sink);
    };
    auto rmdir = [&](const std::string& path) {
        auto sink = std::make_shared<OneShot<PrinterFileChange>>();
        const int sent = agent->remove_printer_directory("dev-1", path, [sink](PrinterFileChange change) {
            sink->set(std::move(change));
        }).native_code;
        REQUIRE(sent == 0);
        return drain_call(dispatcher, *sink);
    };

    const PrinterFileChange moved = move("ok.gcode");
    CHECK(moved.answered);
    CHECK(moved.result == 0);
    CHECK(moved.reason.empty());
    CHECK(moved.err_code == 0u);

    const PrinterFileChange refused_move = move("refused");
    CHECK(refused_move.answered);
    CHECK(refused_move.result == BAMBU_NETWORK_ERR_FILE_NOT_EXIST);
    CHECK(refused_move.reason == "no entry");

    const PrinterFileChange unanswered = move("unanswered");
    CHECK_FALSE(unanswered.answered);
    CHECK(unanswered.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    const PrinterFileChange bad_move = move("bad");
    CHECK_FALSE(bad_move.answered);
    CHECK(bad_move.result == BAMBU_NETWORK_ERR_INVALID_RESULT);

    const PrinterFileChange inconsistent = move("inconsistent");
    CHECK_FALSE(inconsistent.answered);
    CHECK(inconsistent.result == BAMBU_NETWORK_ERR_INVALID_HANDLE);

    const PrinterFileChange made = mkdir("folder");
    CHECK(made.answered);
    CHECK(made.result == 0);
    const PrinterFileChange refused_mkdir = mkdir("refused");
    CHECK(refused_mkdir.answered);
    CHECK(refused_mkdir.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
    CHECK(refused_mkdir.reason == "exists");
    const PrinterFileChange bad_mkdir = mkdir("bad");
    CHECK_FALSE(bad_mkdir.answered);
    CHECK(bad_mkdir.result == BAMBU_NETWORK_ERR_INVALID_RESULT);

    const PrinterFileChange removed = rmdir("folder");
    CHECK(removed.answered);
    CHECK(removed.result == 0);
    const PrinterFileChange refused_rmdir = rmdir("refused");
    CHECK_FALSE(refused_rmdir.answered);
    CHECK(refused_rmdir.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    const PrinterFileChange bad_rmdir = rmdir("bad");
    CHECK_FALSE(bad_rmdir.answered);
    CHECK(bad_rmdir.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
}

TEST_CASE("A printer agent rejects unsafe storage mutation paths before reaching Python", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(R"PY(
    calls = 0
    def files_move(self, dev_id, path, to):
        type(self).calls += 1
        return orca.printer_agent.PrinterFileChange(True, 0)

    def files_mkdir(self, dev_id, path):
        type(self).calls += 1
        return orca.printer_agent.PrinterFileChange(True, 0)

    def files_rmdir(self, dev_id, path):
        type(self).calls += 1
        return orca.printer_agent.PrinterFileChange(True, 0)
)PY");
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    auto expect_rejected = [&](const char* label, const std::function<int(PrinterFileChangeFn)>& send) {
        CAPTURE(label);
        PrinterFileChange change;
        int               calls = 0;
        const int         sent  = send([&](PrinterFileChange value) {
            change = std::move(value);
            ++calls;
        });
        CHECK(sent == BAMBU_NETWORK_ERR_INVALID_HANDLE);
        CHECK(calls == 1);
        CHECK_FALSE(change.answered);
        CHECK(change.result == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    };

    const char* const bad_paths[] = {"../escape.gcode", "/absolute.gcode", "C:drive.gcode", "NUL",
                                     "bad\\path", "dir//file", ".", ""};
    for (const char* bad : bad_paths) {
        expect_rejected(bad, [&](PrinterFileChangeFn callback) {
            return agent->move_printer_file("dev-1", "ok.gcode", bad, std::move(callback)).native_code;
        });
        expect_rejected(bad, [&](PrinterFileChangeFn callback) {
            return agent->move_printer_file("dev-1", bad, "ok.gcode", std::move(callback)).native_code;
        });
        expect_rejected(bad, [&](PrinterFileChangeFn callback) {
            return agent->make_printer_directory("dev-1", bad, std::move(callback)).native_code;
        });
        expect_rejected(bad, [&](PrinterFileChangeFn callback) {
            return agent->remove_printer_directory("dev-1", bad, std::move(callback)).native_code;
        });
    }
    CHECK(agent.instance.attr("calls").cast<int>() == 0);
    CHECK(dispatcher.size() == 0);
}

TEST_CASE("A printer agent file callback is dispatched through the main queue and executed once", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    auto sink = std::make_shared<OneShot<int>>();
    const int sent = agent->delete_printer_file("dev-1", PrinterFileRoot::GCodes, "ok.gcode", [sink](int result) {
        sink->set(result);
    }).native_code;
    REQUIRE(sent == 0);
    CHECK(sink->call_count() == 0);

    wait_for_dispatcher(dispatcher);
    CHECK(sink->call_count() == 0);
    CHECK(dispatcher.size() == 1);
    REQUIRE(dispatcher.run_one());
    CHECK(sink->call_count() == 1);
    CHECK(sink->get() == 0);
    CHECK(dispatcher.size() == 0);
}

TEST_CASE("Invalidating a printer agent file dispatcher settles pending callbacks exactly once", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    auto capability = std::dynamic_pointer_cast<PrinterAgentPluginCapability>(agent.agent);
    REQUIRE(capability);
    auto* iface = static_cast<PluginCapabilityInterface*>(capability.get());

    Dispatcher first;
    set_main_dispatcher(*agent.agent, first);

    auto sink = std::make_shared<OneShot<int>>();
    const int sent = agent->delete_printer_file("dev-1", PrinterFileRoot::GCodes, "ok.gcode", [sink](int result) {
        sink->set(result);
    }).native_code;
    REQUIRE(sent == 0);
    wait_for_dispatcher(first);
    REQUIRE(first.size() == 1);
    CHECK(sink->call_count() == 0);

    SECTION("replacement")
    {
        Dispatcher second;
        set_main_dispatcher(*agent.agent, second);
        CHECK(second.size() == 1);
        REQUIRE(first.run_one());
        CHECK(sink->call_count() == 0);
        REQUIRE(second.run_one());
        CHECK(sink->call_count() == 1);
        CHECK(sink->get() == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(first.size() == 0);
        CHECK(second.size() == 0);
    }
    SECTION("clear")
    {
        clear_main_dispatcher(*agent.agent);
        // Headless fallback delivers the claimed cancellation inline.
        CHECK(sink->call_count() == 1);
        CHECK(sink->get() == BAMBU_NETWORK_ERR_CANCELED);
        REQUIRE(first.run_one());
        CHECK(sink->call_count() == 1);
        CHECK_FALSE(PrinterAgentFileRuntime::instance().has_valid_dispatcher(iface));
    }
    SECTION("reset")
    {
        PrinterAgentFileRuntime::instance().reset();
        // Headless fallback delivers the claimed cancellation inline.
        CHECK(sink->call_count() == 1);
        CHECK(sink->get() == BAMBU_NETWORK_ERR_CANCELED);
        REQUIRE(first.run_one());
        CHECK(sink->call_count() == 1);
        CHECK_FALSE(PrinterAgentFileRuntime::instance().has_valid_dispatcher(iface));
    }
}

TEST_CASE("A printer agent runs file hooks off the submitting thread", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(R"PY(
    def files_list(self, dev_id, root, path, offset):
        import threading
        type(self).worker_is_main = threading.current_thread() is threading.main_thread()
        type(self).worker_ident = threading.get_ident()
        type(self).main_ident = threading.main_thread().ident
        return (0, [], False)
)PY");
    REQUIRE(agent.agent);
    Dispatcher dispatcher;
    set_main_dispatcher(*agent.agent, dispatcher);

    const ListResult result = call_list(*agent.agent, dispatcher, "");
    CHECK(result.result == 0);
    CHECK_FALSE(agent.instance.attr("worker_is_main").cast<bool>());
    const std::uint64_t worker_ident = agent.instance.attr("worker_ident").cast<std::uint64_t>();
    const std::uint64_t main_ident   = agent.instance.attr("main_ident").cast<std::uint64_t>();
    CHECK(worker_ident != main_ident);
}

TEST_CASE("A disabled printer agent rejects file dispatch synchronously", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    auto capability = std::dynamic_pointer_cast<PrinterAgentPluginCapability>(agent.agent);
    REQUIRE(capability);
    capability->initialize_file_hooks();
    capability->set_enabled(false);

    int        list_result = 0;
    int        list_calls  = 0;
    const int  list_sent   = agent->list_printer_files(
        "dev-1", PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<PrinterFileEntry>, bool) {
            list_result = result;
            ++list_calls;
        }).native_code;
    CHECK(list_sent == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(list_result == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(list_calls == 1);

    int chunk_calls = 0;
    int done_calls  = 0;
    const int read_sent = agent->read_printer_file(
        "dev-1", PrinterFileRoot::GCodes, "cube.gcode", 1,
        [&](std::uint64_t, std::string) {
            ++chunk_calls;
            return true;
        },
        [&](int) { ++done_calls; }).native_code;
    CHECK(read_sent == BAMBU_NETWORK_ERR_INVALID_HANDLE);
    CHECK(chunk_calls == 0);
    CHECK(done_calls == 0);
}

TEST_CASE("A queued file operation rejected by the bounded queue answers synchronously", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(FILE_AGENT_BODY);
    REQUIRE(agent.agent);
    auto capability = std::dynamic_pointer_cast<PrinterAgentPluginCapability>(agent.agent);
    REQUIRE(capability);
    auto* iface = static_cast<PluginCapabilityInterface*>(capability.get());

    auto blocked = std::make_shared<BlockingJobState>();
    ReleaseBlockingJob release_guard{blocked};
    auto active = std::make_shared<TestFileJob>(capability);
    active->run_body = [blocked] {
        blocked->mark_started();
        blocked->wait_for_release();
    };
    REQUIRE(PrinterAgentFileRuntime::instance().submit(active) == PrinterAgentFileRuntime::SubmitResult::Accepted);
    bool did_start = false;
    {
        py::gil_scoped_release nogil;
        did_start = blocked->wait_started();
    }
    REQUIRE(did_start);

    auto cancelled = std::make_shared<CounterSignal>();
    for (int i = 0; i < 31; ++i) {
        auto job = std::make_shared<TestFileJob>(capability);
        job->cancel_body = [cancelled](int) { cancelled->increment(); };
        REQUIRE(PrinterAgentFileRuntime::instance().submit(job) == PrinterAgentFileRuntime::SubmitResult::Accepted);
    }

    int       list_result = 0;
    int       list_calls  = 0;
    const int list_sent   = agent->list_printer_files(
        "dev-1", PrinterFileRoot::GCodes, "", 0, [&](int result, std::vector<PrinterFileEntry>, bool) {
            list_result = result;
            ++list_calls;
        }).native_code;
    CHECK(list_sent == BAMBU_NETWORK_ERR_SEND_MSG_FAILED);
    CHECK(list_result == BAMBU_NETWORK_ERR_SEND_MSG_FAILED);
    CHECK(list_calls == 1);

    PrinterAgentFileRuntime::instance().cancel(iface, BAMBU_NETWORK_ERR_CANCELED);
    blocked->release();
    bool drained = false;
    {
        py::gil_scoped_release nogil;
        drained = cancelled->wait_at_least(31);
    }
    REQUIRE(drained);
    CHECK_FALSE(PrinterAgentFileRuntime::instance().has_active_work(iface));
    CHECK(capability->ref_count() == 0);
}

TEST_CASE("A queued read cancelled before it starts reports done on the worker thread", "[PluginPrinterAgent][Python]")
{
    ScopedPluginManager plugin_system;
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    auto agent = make_file_agent(R"PY(
    read_calls = 0
    def files_read(self, dev_id, root, path, offset, length):
        type(self).read_calls += 1
        return (0, b"")
)PY");
    REQUIRE(agent.agent);
    auto capability = std::dynamic_pointer_cast<PrinterAgentPluginCapability>(agent.agent);
    REQUIRE(capability);
    auto* iface = static_cast<PluginCapabilityInterface*>(capability.get());

    auto blocked = std::make_shared<BlockingJobState>();
    ReleaseBlockingJob release_guard{blocked};
    auto active = std::make_shared<TestFileJob>(capability);
    active->run_body = [blocked] {
        blocked->mark_started();
        blocked->wait_for_release();
    };
    REQUIRE(PrinterAgentFileRuntime::instance().submit(active) == PrinterAgentFileRuntime::SubmitResult::Accepted);
    bool did_start = false;
    {
        py::gil_scoped_release nogil;
        did_start = blocked->wait_started();
    }
    REQUIRE(did_start);

    auto state = std::make_shared<ReadState>();
    const std::thread::id submitting_thread = std::this_thread::get_id();
    const int sent = agent->read_printer_file(
        "dev-1", PrinterFileRoot::GCodes, "queued.gcode", 1,
        [state](std::uint64_t offset, std::string bytes) { return state->on_chunk(offset, std::move(bytes)); },
        [state](int result) { state->on_done(result); }).native_code;
    REQUIRE(sent == 0);
    CHECK(state->done_calls == 0);

    PrinterAgentFileRuntime::instance().cancel(iface, BAMBU_NETWORK_ERR_CANCELED);
    blocked->release();
    bool ready = false;
    {
        py::gil_scoped_release nogil;
        ready = state->wait();
    }
    REQUIRE(ready);
    CHECK(state->result == BAMBU_NETWORK_ERR_CANCELED);
    CHECK(state->done_calls == 1);
    CHECK(state->chunk_calls == 0);
    CHECK(state->done_thread == blocked->worker());
    CHECK(state->done_thread != submitting_thread);
    CHECK_FALSE(PrinterAgentFileRuntime::instance().has_active_work(iface));
    CHECK(capability->ref_count() == 0);
    CHECK(agent.instance.attr("read_calls").cast<int>() == 0);
}
